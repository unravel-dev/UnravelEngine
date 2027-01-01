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
 *   - a type survives its compiled file, and loading one that is missing or not a compiled type says it failed, so
 *     the asset reader makes it a failed load rather than a type of default values;
 *   - an edit rewrites only the cells it touches: the other cells' content hashes stay;
 *   - a store's revision names its content among every store's, so a store given another's content by assignment
 *     reads as changed to whoever synced it;
 *   - plants a cell holds keep their bytes through edits that fit its box (no drift);
 *   - the GPU layout uploads only changed cells, keeps a cell in its slot while it fits, moves one that outgrows it
 *     and never lets two slots overlap;
 *   - a GPU cull's two passes keep their counters, records and arguments apart; the occlusion test reads a farthest
 *     depth no nearer than any pixel a plant's screen rectangle holds, at the finest mip where it spans no more
 *     texels than it reads, on odd-sized pyramids, as the shader's own lines do;
 *   - a plant's level follows the models' screen size steps, two levels dither with complementary parameters inside the
 *     fade band, a plant fades out just above the Cull Screen Size and is gone below it;
 *   - a view selects the plants in its frustum and large enough on screen, each record naming its plant;
 *   - a shadow selection puts a plant wholly inside a nearer cascade into that cascade alone;
 *   - thinning by rank is deterministic and a lower density keeps exactly a part of what a higher one keeps;
 *   - a type that thins with distance keeps every plant before its Thinning Screen Size and Thinned To of them at the
 *     cull size, in proportion to the distance between; a plant dithers away without a step, a fifth of those drawn
 *     fading; the vertex shader's measure gives the same progress; a view draws far away only plants
 *     ranked within the share; the settings survive a round trip;
 *   - an impostor's frames: directions round trip through the unfolded octahedron (full and upper half), a view
 *     between frames blends the three frames around it with weights that sum to 1 and pick a frame alone at its own
 *     direction, frame axes are square to each other, and the impostor takes over at its own screen size after
 *     the mesh levels above it, drawn only with a current bake;
 *   - a baked impostor's roughness widens where the normals round a texel disagree, within its own frame, and stays
 *     where they agree, where a texel is alone or uncovered, and never falls;
 *   - placement rules scatter as their mode, type, layer and density say, each from a salt of its own seed and type
 *     (not its place in the list or its other settings), in clusters shared by the rules of the same seed and
 *     cluster size or outside them; a scattered cell grows on its layer, on the ground, within
 *     its height, slope and clusters, at its density, with the same plants and ids each time; a lower density scale,
 *     a narrower slope or a lower density keeps exactly a part of the plants, and a Generate's ids are unique;
 *   - an Around Camera ring grows the cells around the camera with the sources that reach each, keeps the cells it
 *     draws while new sources' cells are made, and does not grow its store with the distance travelled;
 *   - a ring whose sources thin grows a cell's plants ranked below what a view keeps at its nearest point, fewer than
 *     all and every plant its camera draws, here and after coming closer;
 *   - a plant query finds exactly the plants within its sphere or column, in world space, up to its limit;
 *   - a ray query finds exactly the plants whose spheres a world ray meets within its reach, nearest entry first,
 *     scaled, leaning and far down the ray, and leaves out the thinned, the hidden and those of a type without a
 *     sphere; a plant is drawn by view_foliage_plant exactly when select_foliage draws it, as wide as the shader draws
 *     it; a plant's matrix makes
 *     the plant again;
 *   - a moved plant keeps its id, type and flags; a generated one moved is recorded, stays where it was put when the
 *     rules generate again and grows where they place it once the record is cleared;
 *   - the wind a view draws with comes from the scene's first active Wind, its values kept in their ranges, and still
 *     air without one; a type's answer to it holds its bend, flutter, mesh height and wind distance;
 *   - a type's Base Shade reaches the shaders as the log2 of the light its plants' base gets, held to its range, 0 for
 *     a type that draws an impostor, and is kept through a JSON and a binary round trip;
 *   - a plant collides only within the margin past what a body (asleep or awake, led by its speed) and the plant reach,
 *     at the body's height, kept a while longer once made; each colliding plant gets its type's shape where it is
 *     drawn, thinned and hidden plants none; a trunk is a capsule and a rock its mesh's hull, which
 *     rays hit and bodies rest on, reporting the Foliage entity; the colliders follow the bodies, a felled tree, a tree
 *     shown again as its body leaves and a type that stops colliding.
 */

#include "../tests.h"
#include "contact_recorder.h"

#include <engine/foliage/ecs/components/foliage_component.h>
#include <engine/foliage/foliage_collision.h>
#include <engine/foliage/foliage_cull_constants.h>
#include <engine/foliage/foliage_culling.h>
#include <engine/foliage/foliage_far_canopy.h>
#include <engine/foliage/foliage_gi_canopy.h>
#include <engine/foliage/foliage_gpu_store.h>
#include <engine/foliage/foliage_impostor.h>
#include <engine/foliage/foliage_interaction.h>
#include <engine/foliage/foliage_query.h>
#include <engine/foliage/foliage_renderer.h>
#include <engine/foliage/foliage_scatter.h>
#include <engine/ecs/components/transform_component.h>
#include <engine/ecs/ecs.h>
#include <engine/ecs/scene.h>
#include <engine/engine.h>
#include <engine/meta/ecs/components/foliage_component.hpp>
#include <engine/meta/ecs/components/wind_component.hpp>
#include <engine/navigation/nav_sources.h>
#include <engine/physics/backend/physics_backend.h>
#include <engine/physics/ecs/components/character_controller_component.h>
#include <engine/physics/ecs/components/physics_component.h>
#include <engine/rendering/mesh.h>
#include <engine/rendering/ecs/components/wind_component.h>
#include <engine/rendering/ecs/components/light_component.h>
#include <engine/rendering/wind.h>

#include <serialization/associative_archive.h>
#include <serialization/binary_archive.h>
#include <serialization/sparse_document.h>

#include <entt/entity/registry.hpp>
#include <engine/foliage/foliage_store.h>
#include <engine/foliage/foliage_type.h>
#include <engine/meta/foliage/foliage_type.hpp>
#include <engine/rendering/pipeline/deferred/pipeline.h>
#include <engine/assets/asset_manager.h>
#include <engine/terrain/terrain_bake.h>
#include <engine/terrain/terrain_data.h>
#include <engine/terrain/terrain_modifiers.h>
#include <engine/threading/threader.h>

#include <threadpp/thread_pool.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <limits>
#include <map>
#include <random>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <thread>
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
    select.cull_radius = select.radius;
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
    check_near(up, math::vec3(0.0f, 1.0f, 0.0f), 1e-6f, "and unpacks to straight up");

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

void test_type_file()
{
    auto type = std::make_shared<foliage_type>();
    type->density = 7.0f;
    const auto path = temp_path("foliage_type_round_trip.foliage.asset");
    save_to_file_bin(path.string(), type);
    auto loaded = std::make_shared<foliage_type>();
    check(load_from_file_bin(path.string(), loaded) && loaded->density == 7.0f, "a Foliage Type saves and loads");

    const auto broken = temp_path("foliage_type_broken.foliage.asset");
    std::ofstream(broken, std::ios::binary) << "not a compiled Foliage Type";
    auto unread = std::make_shared<foliage_type>();
    check(!load_from_file_bin(broken.string(), unread),
          "loading a file that is not a compiled Foliage Type says it failed");
    auto missing = std::make_shared<foliage_type>();
    check(!load_from_file_bin(temp_path("foliage_type_missing.foliage.asset").string(), missing),
          "loading a missing Foliage Type says it failed");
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
    type.far_impostor_screen_size = 0.0f;
    foliage_lod_table table;
    table.prepare(type, 3, true);
    check(table.lod_count == 4 && table.impostor_lod == 3 && table.screen_sizes.size() == 4,
          "with an impostor a mesh of 3 levels draws 4, the impostor last");
    const auto distant = table.choose(0.03f);
    check(distant.count >= 1 && distant.draws[0].lod == 3, "a plant smaller than the impostor's screen size draws the impostor");
    const auto close = table.choose(0.5f);
    check(close.count >= 1 && close.draws[0].lod < 3, "a near plant draws its mesh");
    // A mesh of many levels: the impostor takes over at its own size, and the levels that would draw only below it
    // are left out.
    table.prepare(type, 6, true);
    check(table.lod_count == 5 && table.impostor_lod == 4 && std::abs(table.screen_sizes.back() - 0.05f) < 1e-6f,
          "the impostor takes over at its own screen size and the levels below it are left out");
    check(table.choose(0.04f).draws[0].lod == 4 && table.choose(0.06f).draws[0].lod == 3,
          "below the impostor's size the impostor draws, above it the coarsest level kept");
    type.impostor_screen_size = 0.5f;
    table.prepare(type, 6, true);
    check(table.lod_count == 2 && table.impostor_lod == 1, "an impostor above level 1's size leaves level 0 alone before it");
    type.impostor_screen_size = 0.05f;
    table.prepare(type, 3, false);
    check(table.lod_count == 3 && table.impostor_lod == 3 && table.far_impostor_lod == 3,
          "without an impostor the levels are the mesh's alone");
    table.prepare(type, 3, true);
    check(table.lod_count == 4 && table.far_impostor_lod == 4, "a Far Impostor Screen Size of 0 draws the full impostor to the cull size");

    // Below the Far Impostor Screen Size the impostor draws its far form, the level after it.
    type.far_impostor_screen_size = 0.02f;
    table.prepare(type, 3, true);
    check(table.lod_count == 5 && table.impostor_lod == 3 && table.far_impostor_lod == 4 &&
              std::abs(table.screen_sizes.back() - 0.02f) < 1e-6f,
          "the far form is the level after the impostor, at its own screen size");
    check(table.choose(0.03f).draws[0].lod == 3 && table.choose(0.015f).draws[0].lod == 4,
          "a plant above the far size draws the impostor, below it the far form");
    const auto handover = table.choose(0.02f);
    check(handover.count == 2 && handover.draws[0].lod == 3 && handover.draws[1].lod == 4,
          "the impostor dithers into its far form across their boundary");
    type.far_impostor_screen_size = 0.08f;
    table.prepare(type, 3, true);
    check(table.lod_count == 4 && table.far_impostor_lod == 4, "a far size above the impostor's draws no far form");
    type.far_impostor_screen_size = 0.005f;
    table.prepare(type, 3, true);
    check(table.lod_count == 4 && table.far_impostor_lod == 4, "a far size below the cull size draws no far form");
    // A mesh whose levels all draw above the impostor keeps them, and the far form takes the level left after it.
    type.far_impostor_screen_size = 0.02f;
    type.lod_screen_sizes = {1.0f, 0.5f, 0.4f, 0.3f, 0.2f, 0.15f, 0.1f};
    table.prepare(type, 6, true);
    check(table.lod_count == FOLIAGE_MAX_LODS && table.impostor_lod == 6 && table.far_impostor_lod == 7,
          "six levels above the impostor keep their places, and the impostor and its far form take the last two");
    table.prepare(type, 7, true);
    check(table.lod_count == FOLIAGE_MAX_LODS && table.impostor_lod == 7 && table.far_impostor_lod == FOLIAGE_MAX_LODS,
          "seven keep theirs too, and with no level left the impostor draws to the cull size");
    type.lod_screen_sizes.clear();
    type.far_impostor_screen_size = 0.02f;
    type.cull_screen_size = 0.01f;
    check(has_foliage_far_impostor(type, 3), "a type has a far form while its mesh's levels leave one for it");
    type.lod_screen_sizes = {1.0f, 0.5f, 0.4f, 0.3f, 0.2f, 0.15f, 0.1f};
    check(!has_foliage_far_impostor(type, 7), "seven levels above the impostor leave none for its far form");
    type.lod_screen_sizes.clear();
    type.use_impostor = false;
    check(!has_foliage_far_impostor(type, 3), "a type without an impostor has no far form");
    type.use_impostor = true;
    foliage_type_draw far_draw;
    far_draw.impostor_lod = 3;
    far_draw.far_impostor_lod = 4;
    check(far_draw.is_impostor_lod(3) && far_draw.is_impostor_lod(4) && !far_draw.is_impostor_lod(2) &&
              !foliage_type_draw{}.is_impostor_lod(0),
          "a draw tells the impostor's levels from the mesh's");
    type.far_impostor_screen_size = 0.0f;
    const math::bbox bounds(math::vec3(-1.0f, 0.0f, -1.0f), math::vec3(1.0f, 5.0f, 1.0f));
    check(!has_current_foliage_impostor(type, bounds, 0.0f), "a type without its atlases has no current impostor");
    const auto source = get_foliage_impostor_source(type, bounds, 0.0f);
    check(get_foliage_impostor_source(type, bounds, 0.0f) == source, "the fingerprint of the same type and bounds is the same");
    const math::bbox taller(math::vec3(-1.0f, 0.0f, -1.0f), math::vec3(1.0f, 6.0f, 1.0f));
    check(get_foliage_impostor_source(type, taller, 0.0f) != source, "a mesh in other bounds asks for a new bake");
    const auto bent = get_foliage_impostor_source(type, bounds, 0.6f);
    check(bent != source && get_foliage_impostor_source(type, bounds, 0.5f) != bent,
          "a mesh whose leaf cards bend toward the canopy by another amount asks for a new bake");
    type.impostor_frames = 12;
    check(get_foliage_impostor_source(type, bounds, 0.0f) != source, "a new frame count asks for a new bake");
    type.impostor_frames = 64;
    check(get_foliage_impostor_layout(type).frames == FOLIAGE_MAX_IMPOSTOR_FRAMES, "the frames are held at the most a bake draws");
    check(rendering::get_impostor_frame_texels(16, 512) == 256 && rendering::get_impostor_frame_texels(8, 128) == 128,
          "frames shrink so the atlas fits the widest a bake draws");
}

/// The red and green bytes of unit @p normal on the G-buffer's octahedron (encodeNormalOctahedron).
auto encode_atlas_normal(math::vec3 normal) -> std::array<uint8_t, 2>
{
    normal /= std::abs(normal.x) + std::abs(normal.y) + std::abs(normal.z);
    math::vec2 xy(normal.x, normal.y);
    if(normal.z < 0.0f)
    {
        xy = math::vec2((1.0f - std::abs(normal.y)) * (normal.x >= 0.0f ? 1.0f : -1.0f),
                        (1.0f - std::abs(normal.x)) * (normal.y >= 0.0f ? 1.0f : -1.0f));
    }
    return {uint8_t(std::lround((xy.x * 0.5f + 0.5f) * 255.0f)), uint8_t(std::lround((xy.y * 0.5f + 0.5f) * 255.0f))};
}

void test_impostor_roughness_spread()
{
    // A 16 texel atlas of 2 x 2 frames: frame (0, 0) faces one way, frame (1, 0) is a checkerboard of normals a right
    // angle apart, frame (0, 1) holds a lone covered texel and frame (1, 1) normals that face opposite ways.
    constexpr uint32_t size = 16;
    constexpr uint32_t frames = 2;
    constexpr uint8_t rough = 128;
    std::vector<uint8_t> color(size * size * 4, 0);
    std::vector<uint8_t> normal(size * size * 4, 0);
    const auto set = [&](uint32_t x, uint32_t y, const math::vec3& n, uint8_t roughness)
    {
        const size_t texel = size_t(y) * size + x;
        const auto bytes = encode_atlas_normal(math::normalize(n));
        color[texel * 4 + 3] = 255;
        normal[texel * 4] = bytes[0];
        normal[texel * 4 + 1] = bytes[1];
        normal[texel * 4 + 2] = roughness;
    };
    for(uint32_t y = 0; y < 8; ++y)
    {
        for(uint32_t x = 0; x < 8; ++x)
        {
            set(x, y, math::vec3(0.2f, 0.9f, 0.3f), rough);
            set(8 + x, y, (x + y) % 2 == 0 ? math::vec3(0.0f, 0.0f, 1.0f) : math::vec3(1.0f, 0.0f, 0.0f), rough);
            set(8 + x, 8 + y, (x + y) % 2 == 0 ? math::vec3(0.0f, 1.0f, 0.0f) : math::vec3(0.0f, -1.0f, 0.0f), rough);
        }
    }
    set(3, 11, math::vec3(-0.5f, 0.2f, -0.8f), 40);
    // An uncovered texel's bytes are left alone.
    normal[(size_t(13) * size + 2) * 4 + 2] = 7;
    const auto before = normal;
    widen_foliage_impostor_roughness(color, normal, size, 0, FOLIAGE_IMPOSTOR_SPREAD_REACH);
    check(normal == before, "an atlas of no frames is left as it is");
    widen_foliage_impostor_roughness(color, normal, size, frames, FOLIAGE_IMPOSTOR_SPREAD_REACH);

    const auto roughness_at = [&](uint32_t x, uint32_t y)
    {
        return normal[(size_t(y) * size + x) * 4 + 2];
    };
    bool agreeing_kept = true;
    bool spread_widened = true;
    bool never_falls = true;
    for(uint32_t y = 0; y < 8; ++y)
    {
        for(uint32_t x = 0; x < 8; ++x)
        {
            agreeing_kept = agreeing_kept && roughness_at(x, y) == rough;
            spread_widened = spread_widened && roughness_at(8 + x, y) > rough;
            never_falls = never_falls && roughness_at(8 + x, 8 + y) >= rough;
        }
    }
    check(agreeing_kept, "texels among normals that agree keep their roughness, beside a frame whose normals do not");
    check(spread_widened, "texels among normals that disagree get rougher");
    // Thirteen normals one way and twelve a right angle away: a mean 0.708 long, widening 0.5 to about 0.77.
    const float centre = float(roughness_at(12, 4)) / 255.0f;
    check(centre > 0.72f && centre < 0.82f, "a spread of right angles widens a roughness of 0.5 to about 0.77");
    check(never_falls && roughness_at(12, 12) == 255, "normals that cancel out make a texel fully rough, never less rough");
    check(roughness_at(3, 11) == 40, "a lone covered texel keeps its roughness");
    check(roughness_at(2, 13) == 7, "an uncovered texel is left as it is");
    const auto normals_same = [&]()
    {
        for(size_t texel = 0; texel < size_t(size) * size; ++texel)
        {
            if(normal[texel * 4] != before[texel * 4] || normal[texel * 4 + 1] != before[texel * 4 + 1] ||
               normal[texel * 4 + 3] != before[texel * 4 + 3])
            {
                return false;
            }
        }
        return true;
    };
    check(normals_same(), "only the roughness channel changes");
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

void test_offset_margin()
{
    // The view of test_view_selection: an offset of 3 m draws the plants whose sphere misses the frustum by less, as far
    // whatever the plant's scale and the component's.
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
    foliage_selection still;
    select_foliage(input, view, still, false);
    constexpr float offset = 3.0f;
    input.types[0].offset_margin = offset;
    foliage_selection moved;
    select_foliage(input, view, moved, false);
    const auto plants = flatten(store);
    const float radius = input.types[0].get_cull_radius();
    bool within_margin = true;
    bool past_sphere = false;
    for(const auto& bucket : moved.buckets)
    {
        for(uint32_t r = bucket.first; r < bucket.first + bucket.count; ++r)
        {
            const auto index = get_foliage_record_index(moved.records[r]);
            require(index < plants.size(), "a record names a plant");
            const auto centre = plants[index].position + input.types[0].center;
            within_margin = within_margin && frustum.test_sphere(math::bsphere(centre, radius + offset));
            past_sphere = past_sphere || !frustum.test_sphere(math::bsphere(centre, radius));
        }
    }
    check(moved.records.size() > still.records.size() && past_sphere,
          "an offset draws the plants it can move into the view though their sphere misses it");
    check(within_margin, "and none farther out than the offset reaches");
    // The GPU cull's row: the component's scale grows the sphere, not the offset, which is in metres.
    input.world = math::scale(math::mat4(1.0f), math::vec3(2.0f));
    foliage_gpu_cull_plan plan;
    plan_foliage_gpu_cull(input, view, plan);
    require(plan.types.size() == 1, "the plan has the type's row");
    check_near(plan.types[0].cull_radius, 2.0f * radius, 1e-4f, "the row's sphere grows with the component's scale");
    check(plan.types[0].offset_margin == offset, "the row carries the offset in metres");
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

/// The bytes of @p instance without its cell index, which a store rewrites when it drops a cell.
auto instance_bytes(foliage_instance instance) -> std::array<uint8_t, sizeof(foliage_instance)>
{
    instance.cell = 0;
    std::array<uint8_t, sizeof(foliage_instance)> bytes{};
    std::memcpy(bytes.data(), &instance, sizeof(instance));
    return bytes;
}

void test_thinned_out_store()
{
    check(foliage_resolve_density(0.4f) == 0.4f && foliage_resolve_density(-1.0f) == 0.0f && foliage_resolve_density(3.0f) == 1.0f &&
              foliage_resolve_density(std::numeric_limits<float>::quiet_NaN()) == 1.0f &&
              foliage_resolve_density(std::numeric_limits<float>::infinity()) == 1.0f,
          "a density resolves to 0 to 1, and to 1 when it is no finite number");
    const auto original = make_grid_store(48, 2.0f);
    auto whole = original;
    check(whole.remove_thinned_out(1.0f) == 0 && whole.remove_thinned_out(std::numeric_limits<float>::quiet_NaN()) == 0 &&
              whole.get_revision() == original.get_revision(),
          "a density of 1 removes no plant and changes nothing");

    constexpr float density = 0.4f;
    std::map<uint32_t, std::array<uint8_t, sizeof(foliage_instance)>> kept_bytes;
    std::map<uint32_t, std::pair<math::vec3, math::vec3>> kept_boxes;
    size_t out_ranked = 0;
    for(const auto& cell : original.get_cells())
    {
        for(const auto& instance : cell.instances)
        {
            if(foliage_thinning_rank(instance.id) < density)
            {
                kept_bytes[instance.id] = instance_bytes(instance);
                kept_boxes[instance.id] = {cell.box_min, cell.box_size};
            }
            else
            {
                ++out_ranked;
            }
        }
    }
    require(out_ranked > 0 && !kept_bytes.empty(), "the grid has plants on both sides of the density");
    auto thinned = original;
    check_eq(thinned.remove_thinned_out(density), out_ranked, "it removes every plant whose rank is not below the density");
    check(thinned.get_revision() != original.get_revision(), "a thinned store has a new revision");
    check_eq(thinned.get_instance_count(), kept_bytes.size(), "and keeps every other plant");
    bool same = true;
    bool cells_indexed = true;
    for(size_t c = 0; c < thinned.get_cells().size(); ++c)
    {
        const auto& cell = thinned.get_cells()[c];
        cells_indexed = cells_indexed && !cell.instances.empty() && thinned.find_cell(cell.x, cell.z) == int(c);
        for(const auto& instance : cell.instances)
        {
            const auto bytes = kept_bytes.find(instance.id);
            const auto box = kept_boxes.find(instance.id);
            same = same && bytes != kept_bytes.end() && bytes->second == instance_bytes(instance) && instance.cell == c &&
                   box->second.first == cell.box_min && box->second.second == cell.box_size;
        }
    }
    check(same, "a kept plant keeps its bytes and its cell its box: it stands exactly where it stood");
    check(cells_indexed, "no cell is left empty, and the cells are found by their place");
    check(thinned.get_max_scale() == original.get_max_scale() && thinned.get_next_id() == original.get_next_id(),
          "the store keeps its largest scale and its next id");

    // What a reader draws at the density, or below it (a component's own Density Scale), is the same plants.
    const auto drawn_ids = [](const foliage_store& store, float drawn_density)
    {
        std::set<uint32_t> ids;
        for(const auto& plant : flatten(store))
        {
            if(foliage_thinning_rank(plant.id) < drawn_density)
            {
                ids.insert(plant.id);
            }
        }
        return ids;
    };
    check(drawn_ids(thinned, density) == drawn_ids(original, density) &&
              drawn_ids(thinned, density * 0.5f) == drawn_ids(original, density * 0.5f),
          "the thinned store draws the plants the whole one draws at the density and below it");

    const auto path = temp_path("foliage_thinned.finst");
    save_to_file_bin(path.string(), std::make_shared<foliage_store>(thinned));
    auto loaded = std::make_shared<foliage_store>();
    check(load_from_file_bin(path.string(), loaded) && loaded->get_instance_count() == thinned.get_instance_count() &&
              loaded->get_cells().size() == thinned.get_cells().size(),
          "a thinned store saves and loads");
    auto missing = std::make_shared<foliage_store>();
    check(!load_from_file_bin(temp_path("foliage_missing.finst").string(), missing), "loading a missing store says it failed");

    auto none = original;
    check(none.remove_thinned_out(0.0f) == original.get_instance_count() && none.get_cells().empty(),
          "a density of 0 removes every plant and every cell");

    check(original.count_kept_instances(1.0f) == original.get_instance_count() &&
              original.count_kept_instances(density) == kept_bytes.size() &&
              original.count_kept_instances(density) == thinned.count_kept_instances(density) &&
              thinned.count_kept_instances(density * 0.5f) == drawn_ids(original, density * 0.5f).size(),
          "a store and its thinned copy count the same plants at the density and below it");

    // The largest plant left out: the thinned store still reaches as the whole one does, saved and loaded too.
    uint32_t tall_id = FOLIAGE_GENERATED_ID_BIT;
    while(foliage_thinning_rank(tall_id) < density)
    {
        ++tall_id;
    }
    auto with_tall = make_grid_store(8, 2.0f);
    std::vector<foliage_placement> tall = {make_plant(math::vec3(3.0f, 0.0f, 3.0f), 0.0f, 3.0f)};
    tall.front().id = tall_id;
    with_tall.add(tall);
    require(with_tall.get_max_scale() == 3.0f, "the tall plant is the store's largest");
    auto thinned_tall = std::make_shared<foliage_store>(with_tall);
    thinned_tall->remove_thinned_out(density);
    check(thinned_tall->get_max_scale() == 3.0f && thinned_tall->get_thinned_max_scale() == 3.0f &&
              thinned_tall->get_thinned_density() == density,
          "a thinned store keeps the largest scale of the store it was thinned out of, and its density");
    const auto tall_path = temp_path("foliage_thinned_tall.finst");
    save_to_file_bin(tall_path.string(), thinned_tall);
    auto tall_loaded = std::make_shared<foliage_store>();
    check(load_from_file_bin(tall_path.string(), tall_loaded) && tall_loaded->get_max_scale() == 3.0f &&
              tall_loaded->get_thinned_density() == density &&
              tall_loaded->count_kept_instances(density) == tall_loaded->get_instance_count() &&
              tall_loaded->count_kept_instances(density * 0.5f) == with_tall.count_kept_instances(density * 0.5f),
          "and once saved and loaded, counting every plant it holds at its density and the right ones below it");
    auto erased_tall = std::make_shared<foliage_store>(with_tall);
    erased_tall->remove(math::vec3(0.0f),
                        -1.0f,
                        [tall_id](const foliage_placement& plant)
                        {
                            return plant.id == tall_id;
                        });
    save_to_file_bin(tall_path.string(), erased_tall);
    auto erased_loaded = std::make_shared<foliage_store>();
    check(load_from_file_bin(tall_path.string(), erased_loaded) && erased_loaded->get_max_scale() == 1.0f &&
              erased_loaded->get_thinned_max_scale() == 0.0f && erased_loaded->get_thinned_density() == 1.0f,
          "a store never thinned works its largest scale out from its plants when it loads");
}

void test_erased_generated()
{
    foliage_store store;
    std::vector<foliage_placement> plants;
    for(uint32_t i = 0; i < 6; ++i)
    {
        plants.push_back(make_plant(math::vec3(float(i) * 3.0f, 0.0f, 1.0f)));
        // Every other plant generated, with the ids a Generate gives.
        if(i % 2 == 0)
        {
            plants.back().id = FOLIAGE_GENERATED_ID_BIT | (100u - i);
            plants.back().flags = foliage_flag_generated;
        }
        else
        {
            plants.back().flags = foliage_flag_painted;
        }
    }
    store.add(plants);
    const auto revision = store.get_revision();
    check(store.add_erased_generated(plants), "erasing generated plants records them");
    const uint32_t g = FOLIAGE_GENERATED_ID_BIT;
    check(store.get_erased_generated() == std::vector<uint32_t>{g | 96u, g | 98u, g | 100u},
          "the generated ones alone, in order: painted plants never grow again");
    check(!store.add_erased_generated(plants), "erasing them again records nothing new");
    check(store.is_erased_generated(g | 98u) && !store.is_erased_generated(plants[1].id),
          "a recorded id is found, a painted one is not");
    check(store.get_revision() == revision, "the record changes no cell");

    const auto path = temp_path("foliage_erased.finst");
    save_to_file_bin(path.string(), std::make_shared<foliage_store>(store));
    auto loaded = std::make_shared<foliage_store>();
    check(load_from_file_bin(path.string(), loaded) && loaded->get_erased_generated() == store.get_erased_generated(),
          "the record is saved with the store");
    store.set_erased_generated({g | 7u, g | 3u, g | 7u});
    check(store.get_erased_generated() == std::vector<uint32_t>{g | 3u, g | 7u},
          "a record set whole is put in order, each id once");
    store.set_erased_generated({});
    save_to_file_bin(path.string(), std::make_shared<foliage_store>(store));
    check(load_from_file_bin(path.string(), loaded) && loaded->get_erased_generated().empty(),
          "a store loaded again takes the record it was saved with, an empty one too");
}

void test_generated_id_collisions()
{
    const auto make = [](uint32_t id, float x)
    {
        auto plant = make_plant(math::vec3(x, 0.0f, 0.0f));
        plant.id = FOLIAGE_GENERATED_ID_BIT | id;
        plant.flags = foliage_flag_generated;
        return plant;
    };
    // Two plants the generator gives one id, and a third.
    const std::vector<foliage_placement> raw = {make(5u, 1.0f), make(5u, 2.0f), make(9u, 3.0f)};
    auto all = raw;
    resolve_foliage_generated_ids(all);
    const uint32_t shared = FOLIAGE_GENERATED_ID_BIT | 5u;
    check(all[0].id != all[1].id && all[0].id != shared && all[1].id != shared &&
              (all[0].id & FOLIAGE_GENERATED_ID_BIT) != 0 && (all[1].id & FOLIAGE_GENERATED_ID_BIT) != 0,
          "plants sharing an id each get one of their own, from their place, neither keeps the shared one");
    check(all[2].id == (FOLIAGE_GENERATED_ID_BIT | 9u), "a plant with an id of its own keeps it");
    auto reversed = std::vector<foliage_placement>{raw[1], raw[0], raw[2]};
    resolve_foliage_generated_ids(reversed);
    check(reversed[0].id == all[1].id && reversed[1].id == all[0].id && reversed[2].id == all[2].id,
          "a plant's id does not depend on the plants before it");
    auto without_first = std::vector<foliage_placement>{raw[1], raw[2]};
    resolve_foliage_generated_ids(without_first);
    check(without_first[0].id == shared && without_first[0].id != all[0].id,
          "once the first is gone the second takes the generator's id, never the first's: an erased first plant "
          "cannot hide the second");

    // A later plant whose own id is the one the first of the pair would be hashed to keeps it.
    const float place[2] = {1.0f, 0.0f};
    const uint32_t hashed = uint32_t(foliage_mix_key(shared, place, sizeof(place))) | FOLIAGE_GENERATED_ID_BIT;
    require(hashed == all[0].id, "the first of the pair took the hash of its place");
    auto taken = raw;
    taken.push_back(make(hashed & ~FOLIAGE_GENERATED_ID_BIT, 4.0f));
    resolve_foliage_generated_ids(taken);
    check(taken[3].id == hashed && taken[0].id != hashed && taken[0].id != taken[1].id,
          "a plant keeps an id no other plant was given, whoever else hashes to it");
    // Sink and lean change a plant's height alone: its id stays.
    auto raised = raw;
    raised[0].position.y = 2.5f;
    resolve_foliage_generated_ids(raised);
    check(raised[0].id == all[0].id, "a plant's height does not change the id its place gives it");
}

void test_generated_key()
{
    std::vector<foliage_scatter_source> sources(2);
    sources[0].type = 0;
    sources[0].density = 0.05f;
    sources[0].salt = 11u;
    sources[1].type = 1;
    sources[1].density = 0.2f;
    sources[1].salt = 12u;
    std::vector<asset_handle<foliage_type>> palette(2);
    const uint64_t key = get_foliage_generated_key(sources, palette, 77u);
    check(key != 0 && key == get_foliage_generated_key(sources, palette, 77u),
          "the same rules over the same terrain give the same key, never 0");
    check(get_foliage_generated_key(sources, palette, 78u) != key, "another terrain bake gives another key");
    check(get_foliage_generated_key({}, palette, 77u) != key && get_foliage_generated_key({}, palette, 77u) != 0,
          "no rules at all give a key of their own");

    const math::mat4 placement = glm::translate(math::mat4(1.0f), math::vec3(1200.0f, -40.0f, 3500.0f));
    auto nudged = placement;
    nudged[3][0] = std::nextafter(nudged[3][0], 2000.0f);
    check(is_same_foliage_placement(placement, nudged), "a placement computed another way, its last bit apart, is the same");
    check(!is_same_foliage_placement(placement, glm::translate(placement, math::vec3(0.0f, 0.5f, 0.0f))) &&
              !is_same_foliage_placement(placement, glm::translate(placement, math::vec3(0.3f, 0.0f, 0.0f))) &&
              !is_same_foliage_placement(placement, glm::translate(placement, math::vec3(0.0f, 0.0f, 0.01f))),
          "a terrain moved in the component is not, a centimetre too, kilometres from its origin");
    check(!is_same_foliage_placement(placement, glm::rotate(placement, 0.01f, math::vec3(0.0f, 1.0f, 0.0f))),
          "nor one turned a hundredth of a radian");
    std::vector<std::function<void(foliage_scatter_source&)>> edits = {[](auto& s) { s.density *= 2.0f; },
                                                                       [](auto& s) { s.salt += 1u; },
                                                                       [](auto& s) { s.layer = 3u; },
                                                                       [](auto& s) { s.scale_range.y = 2.0f; },
                                                                       [](auto& s) { s.sink = 0.1f; },
                                                                       [](auto& s) { s.align_to_normal = 1.0f; },
                                                                       [](auto& s) { s.random_yaw = false; },
                                                                       [](auto& s) { s.min_up = 0.5f; },
                                                                       [](auto& s) { s.height.max = 10.0f; },
                                                                       [](auto& s) { s.cluster_size = 8.0f; },
                                                                       [](auto& s) { s.outside_clusters = true; },
                                                                       [](auto& s) { s.cluster_salt = 5u; }};
    bool every_edit_counts = true;
    for(const auto& edit : edits)
    {
        auto changed = sources;
        edit(changed[1]);
        every_edit_counts = every_edit_counts && get_foliage_generated_key(changed, palette, 77u) != key;
    }
    check(every_edit_counts, "every setting Generate reads changes the key");
    auto fewer = sources;
    fewer.pop_back();
    check(get_foliage_generated_key(fewer, palette, 77u) != key, "a rule fewer gives another key");
    auto reach = sources;
    reach[1].reach = 200.0f;
    reach[1].thinning_scale = 0.5f;
    check(get_foliage_generated_key(reach, palette, 77u) == key, "what only Around Camera rules read leaves it");

    foliage_store store;
    store.set_generated_key(key);
    store.set_generated_placement(placement);
    const auto path = temp_path("foliage_generated_key.finst");
    save_to_file_bin(path.string(), std::make_shared<foliage_store>(store));
    auto loaded = std::make_shared<foliage_store>();
    check(load_from_file_bin(path.string(), loaded) && loaded->get_generated_key() == key &&
              loaded->get_generated_placement() == placement,
          "the store keeps the key and the placement it was given");
}

void test_distance_thinning()
{
    // The table: nothing thins above the Thinning Screen Size, all of the thinning is done at the cull size, and it runs
    // in proportion to the distance between (a screen size falls as one over the distance).
    foliage_type type;
    type.cull_screen_size = 0.01f;
    type.thinning_screen_size = 0.04f;
    type.thinning_keep = 0.25f;
    type.ground_blend = 0.8f;
    foliage_lod_table table;
    table.prepare(type, 1);
    check(table.get_thinning_progress(0.05f) == 0.0f, "above the Thinning Screen Size nothing thins");
    check_near(table.get_thinning_progress(0.04f), 0.0f, 1e-6f, "thinning starts at the Thinning Screen Size");
    check_near(table.get_thinning_progress(0.01f), 1.0f, 1e-6f, "and is done at the Cull Screen Size");
    check_near(table.get_thinning_progress(1.0f / 62.5f), 0.5f, 1e-5f, "half way in distance is half way through");
    check_near(table.get_thinning_share(0.01f), 0.25f, 1e-6f, "Thinned To of the plants are left at the cull size");
    check_near(table.get_thinning_share(0.05f), 1.0f, 0.0f, "every plant is kept before thinning starts");
    foliage_type off = type;
    off.thinning_screen_size = 0.01f;
    foliage_lod_table untouched;
    untouched.prepare(off, 1);
    check(untouched.thinning_screen_size == 0.0f && untouched.get_thinning_share(0.011f) == 1.0f,
          "a Thinning Screen Size not above the Cull Screen Size thins none");
    foliage_type sparse = type;
    sparse.thinning_keep = 0.0f;
    foliage_lod_table floor_table;
    floor_table.prepare(sparse, 1);
    check(floor_table.thinning_keep == FOLIAGE_MIN_THINNING_KEEP, "thinning keeps at least the fewest plants it may");

    // A plant's presence: whole while its rank is well within the share, gone past it, and falling steadily as the
    // share falls, never by a step.
    check(get_foliage_thinning_presence(0.99f, 1.0f) == 1.0f, "every plant is whole while all are kept");
    check(get_foliage_thinning_presence(0.55f, 0.4f) == 0.0f, "a plant ranked past the share and its fade is gone");
    check(get_foliage_thinning_presence(0.1f, 0.5f) == 1.0f, "a plant ranked well within the share is whole");
    bool steady = true;
    float most_step = 0.0f;
    for(const float rank : {0.3f, 0.7f, 0.98f})
    {
        float last = 1.0f;
        for(int step = 0; step <= 2000; ++step)
        {
            const float share = 1.0f - 0.95f * float(step) / 2000.0f;
            const float presence = get_foliage_thinning_presence(rank, share);
            steady = steady && presence <= last + 1e-6f;
            most_step = std::max(most_step, last - presence);
            last = presence;
        }
    }
    check(steady, "a plant's presence only falls as the share falls");
    check(most_step < 0.05f, "a plant's presence falls without a step: the largest is " + std::to_string(most_step));
    int fading = 0;
    int kept = 0;
    for(int i = 0; i < 10000; ++i)
    {
        const float presence = get_foliage_thinning_presence(float(i) / 10000.0f, 0.4f);
        kept += presence > 0.0f ? 1 : 0;
        fading += presence > 0.0f && presence < 1.0f ? 1 : 0;
    }
    check(float(fading) <= FOLIAGE_THINNING_FADE / (1.0f + FOLIAGE_THINNING_FADE) * float(kept) + 1.0f, "a fifth of the plants drawn are fading");

    // A plant thinning leaves partly out draws its base level alone, dithered by its presence.
    const auto half = table.choose(0.02f, 0.5f);
    check(half.count == 1 && half.draws[0].lod == 0 && half.draws[0].param == 0.5f, "a half present plant draws half its pixels");
    check(table.choose(0.02f, 0.0f).count == 0, "a plant thinning leaves out is not drawn");

    // The vertex shader's measure (get_foliage_type_thinning) gives the table's progress for any plant.
    foliage_select_type select;
    select.is_drawn = true;
    select.lods = table;
    select.radius = 3.0f;
    const float focal = 1.7f;
    const float world_scale = 2.0f;
    const float distance_scale = 1.3f;
    const auto thinning_draw = get_foliage_type_thinning(select, type, focal, world_scale, distance_scale);
    bool matches = true;
    for(const float distance : {10.0f, 400.0f, 900.0f, 1500.0f, 2200.0f, 5000.0f})
    {
        for(const float scale : {0.5f, 1.0f, 1.7f})
        {
            const float size = get_foliage_screen_size(select.radius * world_scale * scale, distance * distance, focal) * distance_scale;
            const float shader = std::clamp(thinning_draw.x * distance / scale - thinning_draw.y, 0.0f, 1.0f);
            matches = matches && std::abs(shader - table.get_thinning_progress(size)) < 1e-4f;
        }
    }
    check(matches, "the vertex shader's progress matches the table's at every distance and scale");
    check(thinning_draw.z == 0.25f && thinning_draw.w == 0.8f, "the shader gets the share left and the Ground Blend");
    check(get_foliage_type_thinning(make_select_type(1), type, focal, world_scale, distance_scale) == math::vec4(0.0f),
          "a type that does not thin gets nothing");

    // A view keeps every near plant, and far away only the plants ranked within the share at their size.
    const auto store = make_grid_store(96, 2.0f);
    const auto infos = make_infos(store);
    foliage_select_input input;
    input.store = &store;
    input.cells = &infos;
    auto thinning = make_select_type(1);
    // The 5.7 m sphere covers 0.1 of the view at 57 m and the cull size at 574 m.
    foliage_type far_type;
    far_type.cull_screen_size = 0.01f;
    far_type.thinning_screen_size = 0.1f;
    far_type.thinning_keep = 0.2f;
    thinning.lods.prepare(far_type, 1);
    input.types = {thinning};
    foliage_select_view view;
    view.eye = math::vec3(0.0f, 5.0f, 0.0f);
    view.focal = 1.0f;
    foliage_selection selection;
    select_foliage(input, view, selection, false);
    const auto plants = flatten(store);
    std::vector<float> drawn(plants.size(), 0.0f);
    for(const auto& record : selection.records)
    {
        drawn[get_foliage_record_index(record)] = record.param == 0.0f ? 1.0f : record.param;
    }
    int near_count = 0;
    int near_drawn = 0;
    int far_count = 0;
    float far_drawn = 0.0f;
    bool within_share = true;
    for(size_t i = 0; i < plants.size(); ++i)
    {
        const math::vec3 centre = plants[i].position + math::vec3(0.0f, 5.0f, 0.0f);
        const float distance = math::length(centre - view.eye);
        const float size = get_foliage_screen_size(thinning.radius, distance * distance, view.focal);
        const float share = thinning.lods.get_thinning_share(size);
        const float rank = foliage_thinning_rank(plants[i].id);
        if(distance < 50.0f)
        {
            ++near_count;
            near_drawn += drawn[i] == 1.0f ? 1 : 0;
        }
        else if(distance > 170.0f)
        {
            ++far_count;
            far_drawn += drawn[i];
            // A drawn plant ranks within the fade below the share, and is whole within the share.
            within_share = within_share && (drawn[i] == 0.0f || rank < share * (1.0f + FOLIAGE_THINNING_FADE) + 1e-4f) &&
                           (rank > share - 1e-4f || drawn[i] == 1.0f);
        }
    }
    check(near_count > 0 && near_drawn == near_count, "every plant before thinning starts is drawn whole");
    const float far_share = far_count > 0 ? far_drawn / float(far_count) : 0.0f;
    // Between 170 m and the grid's far corner (about 270 m) the share kept runs from about 0.83 to 0.67; the fading
    // plants above it add an eighth of it in pixels.
    check(far_count > 0 && far_share > 0.7f && far_share < 0.95f, "far away about the share kept is drawn: " + std::to_string(far_share));
    check(within_share, "far away only plants ranked near the share are drawn, those within it whole");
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
    const shadow_caster_view views[2] = {{&faces[0]}, {&faces[1], &faces[0]}};
    foliage_select_view camera;
    camera.eye = math::vec3(0.0f, 20.0f, 0.0f);
    camera.focal = 1.0f;
    foliage_selection selection;
    select_foliage_shadows(input, camera, {views, 2}, selection, false);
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
    select_foliage_shadows(input, camera, {views, 2}, selection, false);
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
              (row.flags_and_levels >> 8u) == input.types[1].lods.lod_count &&
              input.types[1].lods.lod_count > input.types[1].lods.far_impostor_lod &&
              row.screen_sizes[0] == input.types[1].lods.screen_sizes[0],
          "a type's row carries its flags, its levels (the impostor's and its far form's included) and their sizes");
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
    // A type that thins out carries its thinning in its row, draws fewer plants than without it, and the plan has room
    // for them. From about 50 m (its 5.7 m sphere covers 0.2 of this view there) to its cull size near 500 m: past
    // about 200 m the share kept falls below 0.8, where plants start to go.
    foliage_type thinning_type;
    thinning_type.cull_screen_size = 0.02f;
    input.types[0].lods.prepare(thinning_type, 4);
    foliage_selection whole;
    select_foliage(input, view, whole, false);
    thinning_type.thinning_screen_size = 0.2f;
    thinning_type.thinning_keep = 0.3f;
    input.types[0].lods.prepare(thinning_type, 4);
    foliage_selection thinned;
    select_foliage(input, view, thinned, false);
    foliage_gpu_cull_plan thinned_plan;
    plan_foliage_gpu_cull(input, view, thinned_plan);
    require(thinned_plan.types.size() == input.types.size(), "a row a type");
    check(thinned_plan.types[0].thinning_screen_size == 0.2f && thinned_plan.types[0].thinning_keep == 0.3f &&
              thinned_plan.types[1].thinning_screen_size == 0.0f,
          "a type's row carries its thinning, none for a type that does not thin");
    check(thinned.records.size() < whole.records.size(),
          "a thinning type draws fewer plants: " + std::to_string(thinned.records.size()) + " of " + std::to_string(whole.records.size()));
    check(plan_holds_selection(thinned_plan, thinned, input.types.size()), "every run has room for what the CPU draws of a thinning type");
    // A type drawing an impostor does not thin.
    foliage_type impostor_thinning = impostor_type;
    impostor_thinning.use_impostor = true;
    impostor_thinning.thinning_screen_size = 0.05f;
    foliage_lod_table impostor_table;
    impostor_table.prepare(impostor_thinning, 3, true);
    check(impostor_table.thinning_screen_size == 0.0f && impostor_table.get_thinning_share(0.006f) == 1.0f,
          "a type drawing an impostor does not thin");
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
        // Coarser levels that grow past the full-detail one: culled by a wider sphere than their size is measured by.
        input.types[2].cull_radius = 2.1f;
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
            const shadow_caster_view views[2] = {{&faces[0]}, {&faces[1], &faces[0]}};
            const foliage_shadow_faces light{views, 2, uint8_t(camera % 2)};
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
    const shadow_caster_view views[2] = {{&faces[0]}, {&faces[1], &faces[0]}};
    foliage_select_view camera;
    camera.eye = math::vec3(20.0f, 20.0f, 20.0f);
    camera.focal = 1.0f;
    for(uint8_t bias = 0; bias < 2; ++bias)
    {
        const foliage_shadow_faces light{views, 2, bias};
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
    const math::frustum everything;
    std::array<shadow_caster_view, FOLIAGE_CULL_MAX_FACES + 1> many;
    many.fill({&everything});
    foliage_gpu_cull_plan plan;
    plan_foliage_gpu_shadow_cull(input, camera, foliage_shadow_faces{many.data(), uint8_t(many.size())}, plan);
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
    const auto plant_test = read_text(shaders + "/foliage/foliage_cull.sh");
    const auto cull = read_text(shaders + "/foliage/cs_foliage_cull.eshader");
    const auto occlusion = read_text(shaders + "/foliage/cs_foliage_occlusion.eshader");
    check(plant_test.find("u_foliage_cull_planes[FOLIAGE_CULL_PLANES]") != std::string::npos &&
              plant_test.find("#include \"foliage_cull_constants.sh\"") != std::string::npos,
          "foliage_cull.sh takes its plane count from the mirror");
    for(const auto* kernel : {&cull, &occlusion})
    {
        check(kernel->find("NUM_THREADS(FOLIAGE_CULL_GROUP, 1, 1)") != std::string::npos &&
                  kernel->find("#include \"foliage_cull.sh\"") != std::string::npos,
              "the cull kernels take their group size from the mirror and their test from foliage_cull.sh");
    }
    const auto occlusion_define = occlusion.find("#define FOLIAGE_CULL_OCCLUSION 1");
    check(occlusion_define != std::string::npos && occlusion_define < occlusion.find("#include \"foliage_cull.sh\""),
          "cs_foliage_occlusion.eshader turns the occlusion test on before it includes foliage_cull.sh");
    const auto args = read_text(shaders + "/foliage/cs_foliage_draw_args.eshader");
    check(args.find("foliage_cull_constants.sh") != std::string::npos, "cs_foliage_draw_args.eshader reads the mirror");
#endif
}

void test_gpu_cull_two_pass_layout()
{
    // One pass: the counters, records and arguments the plan and its draws need, nothing after them.
    foliage_gpu_cull_layout layout{12, 500, 7};
    check(layout.get_counter_count() == 14 && layout.get_record_capacity() == 500 && layout.get_args_capacity() == 7 &&
              layout.get_drawn_counter() == 12,
          "one pass holds a counter a key, the plants drawn and their triangles, the plan's records and an argument a draw");
    // One pass that puts plants aside: a counter for them, and still no record or argument past the first pass's.
    layout.has_occlusion = true;
    check(layout.get_hidden_counter() < layout.get_counter_count() && layout.get_record_capacity() == 500 && layout.get_args_capacity() == 7,
          "a pass that hides plants with no second one after it draws from the plan's records and an argument a draw");
    // Two passes: the second's counters, records and arguments after the first's, the dispatch after every draw, and no
    // two of them share a slot.
    layout.has_second_pass = true;
    std::set<uint32_t> counters;
    for(uint32_t key = 0; key < layout.key_count; ++key)
    {
        counters.insert(key);
        counters.insert(layout.get_revealed_counter_base() + key);
    }
    counters.insert(layout.get_drawn_counter());
    counters.insert(layout.get_drawn_counter() + 1);
    counters.insert(layout.get_hidden_counter());
    check(counters.size() == 2 * layout.key_count + 3 && *counters.rbegin() < layout.get_counter_count(),
          "the two passes' counters, the plants drawn, their triangles and the plants put aside each have a counter of "
          "their own");
    check(layout.get_revealed_record_base() >= layout.record_count && layout.get_revealed_record_base() + layout.record_count <= layout.get_record_capacity(),
          "the second pass's records lie after the first's, as many as the first's");
    check(layout.get_revealed_draw_base() >= layout.draw_count && layout.get_revealed_draw_base() + layout.draw_count <= layout.get_reveal_dispatch() &&
              layout.get_reveal_dispatch() < layout.get_args_capacity(),
          "the second pass's arguments lie after the first's, and its dispatch after them");
#ifdef GI_TESTS_SHADER_DIR
    // The variants the culler loads.
    const std::string shaders = GI_TESTS_SHADER_DIR;
    const auto occlusion = read_text(shaders + "/foliage/cs_foliage_occlusion.eshader");
    const auto args = read_text(shaders + "/foliage/cs_foliage_draw_args.eshader");
    const std::regex revealed_variant(R"(\nrevealed\s+FOLIAGE_CULL_REVEALED\s*\n)");
    const std::regex reveal_variant(R"(\nreveal\s+FOLIAGE_DRAW_REVEAL\s*\n)");
    check(std::regex_search(occlusion, revealed_variant) && std::regex_search(args, reveal_variant),
          "the occlusion kernel has its revealed variant, the argument kernel its reveal variant");
#endif
}

/// A mip of a farthest-depth pyramid, row by row.
struct depth_mip
{
    int width = 0;
    int height = 0;
    std::vector<float> depth;

    auto at(int x, int y) const -> float
    {
        return depth[size_t(y) * size_t(width) + size_t(x)];
    }
};

/// The farthest-depth pyramid the farthest variants of cs_hiz_generate and cs_hiz_downsample make of the depth image @p base:
/// each texel the farthest (the least, camera depth being reversed) of the 2 x 2 texels under it, 3 along an odd
/// dimension of the image or mip above, from half the size of the image down to 1 x 1.
auto make_farthest_pyramid(const depth_mip& base) -> std::vector<depth_mip>
{
    std::vector<depth_mip> pyramid{base};
    while(pyramid.back().width > 1 || pyramid.back().height > 1)
    {
        const auto& input = pyramid.back();
        depth_mip mip{std::max(input.width >> 1, 1), std::max(input.height >> 1, 1), {}};
        mip.depth.resize(size_t(mip.width) * size_t(mip.height));
        const int footprint_x = 2 + (input.width & 1);
        const int footprint_y = 2 + (input.height & 1);
        for(int y = 0; y < mip.height; ++y)
        {
            for(int x = 0; x < mip.width; ++x)
            {
                float farthest = 1.0f;
                for(int dy = 0; dy < footprint_y; ++dy)
                {
                    for(int dx = 0; dx < footprint_x; ++dx)
                    {
                        farthest = std::min(farthest, input.at(std::min(x * 2 + dx, input.width - 1), std::min(y * 2 + dy, input.height - 1)));
                    }
                }
                mip.depth[size_t(y) * size_t(mip.width) + size_t(x)] = farthest;
            }
        }
        pyramid.push_back(std::move(mip));
    }
    pyramid.erase(pyramid.begin());
    return pyramid;
}

/// Checks that the shader has @p lines, with which it @p does what a model here does.
void check_occlusion_lines(const std::string& does, std::initializer_list<const char*> lines)
{
#ifdef GI_TESTS_SHADER_DIR
    const auto shader = read_text(std::string(GI_TESTS_SHADER_DIR) + "/occlusion.sh") +
                        read_text(std::string(GI_TESTS_SHADER_DIR) + "/farthest_depth.sh");
    for(const char* line : lines)
    {
        check(shader.find(line) != std::string::npos, "occlusion.sh " + does + " as the model does: " + line);
    }
#endif
}

/// The most texels it reads each way (occlusion.sh OCCLUSION_TEXELS).
constexpr int occlusion_texels = 8;

/// The farthest depth is_rectangle_occluded (occlusion.sh) reads for what projects to the
/// normalized device rectangle @p low to @p high (y up), line by line as the shader does; @p mip_used receives the mip
/// it reads. 2, past any depth, for what lies wholly off the screen, which the shader never hides.
auto read_occlusion_rectangle(const std::vector<depth_mip>& pyramid, math::vec2 low, math::vec2 high, int& mip_used) -> float
{
    if(low.x >= 1.0f || low.y >= 1.0f || high.x <= -1.0f || high.y <= -1.0f)
    {
        return 2.0f;
    }
    const math::vec2 size(float(pyramid.front().width), float(pyramid.front().height));
    const math::vec2 texel_low = math::clamp(math::vec2(low.x * 0.5f + 0.5f, 0.5f - high.y * 0.5f) * size, math::vec2(0.0f), size);
    const math::vec2 texel_high = math::clamp(math::vec2(high.x * 0.5f + 0.5f, 0.5f - low.y * 0.5f) * size, math::vec2(0.0f), size);
    const math::vec2 extent = texel_high - texel_low;
    const float largest = std::max(std::max(extent.x, extent.y) / float(occlusion_texels - 1), 1.0f);
    int mip = int(std::ceil(std::log2(largest)));
    mip += largest > float(1 << mip) ? 1 : 0;
    mip = std::clamp(mip, 0, int(pyramid.size()) - 1);
    const auto& level = pyramid[size_t(mip)];
    const float to_mip = 1.0f / float(1 << mip);
    const int first_x = std::min(int(texel_low.x * to_mip), level.width - 1);
    const int first_y = std::min(int(texel_low.y * to_mip), level.height - 1);
    const int last_x = std::min(int(texel_high.x * to_mip), level.width - 1);
    const int last_y = std::min(int(texel_high.y * to_mip), level.height - 1);
    mip_used = mip;
    float farthest = 1.0f;
    for(int y = first_y; y <= last_y; ++y)
    {
        for(int x = first_x; x <= last_x; ++x)
        {
            farthest = std::min(farthest, level.at(x, y));
        }
    }
    return farthest;
}

void test_occlusion_pyramid_coverage()
{
    // An odd-sized depth image: every mip but the last has an odd dimension somewhere.
    std::mt19937 random(20261201u);
    std::uniform_real_distribution<float> unit(0.0f, 1.0f);
    depth_mip base{37, 23, {}};
    base.depth.resize(size_t(base.width) * size_t(base.height));
    for(auto& depth : base.depth)
    {
        depth = unit(random);
    }
    const auto pyramid = make_farthest_pyramid(base);
    check(pyramid.size() == 5 && pyramid.front().width == 18 && pyramid.back().width == 1 && pyramid.back().height == 1,
          "the pyramid of a 37 x 23 image has five mips, from 18 x 11 down to 1 x 1");
    // The depth a rectangle reads is never nearer than a pixel whose centre it holds (row 0 at the top, at y = 1):
    // what it hides is hidden there.
    const auto pixel_centre = [&](int x, int y)
    {
        return math::vec2((float(x) + 0.5f) / float(base.width) * 2.0f - 1.0f, 1.0f - (float(y) + 0.5f) / float(base.height) * 2.0f);
    };
    bool is_conservative = true;
    bool is_finest = true;
    int coarsest_read = 0;
    std::uniform_real_distribution<float> corner(-1.3f, 1.1f);
    std::uniform_real_distribution<float> extent(0.0f, 1.6f);
    for(int sample = 0; sample < 20000; ++sample)
    {
        const math::vec2 low(corner(random), corner(random));
        const math::vec2 high = low + math::vec2(extent(random), extent(random) * (sample % 3 == 0 ? 0.03f : 1.0f));
        float farthest_covered = 2.0f;
        for(int y = 0; y < base.height; ++y)
        {
            for(int x = 0; x < base.width; ++x)
            {
                const auto centre = pixel_centre(x, y);
                if(centre.x >= low.x && centre.x <= high.x && centre.y >= low.y && centre.y <= high.y)
                {
                    farthest_covered = std::min(farthest_covered, base.at(x, y));
                }
            }
        }
        int mip = 0;
        const float read = read_occlusion_rectangle(pyramid, low, high, mip);
        is_conservative = is_conservative && read <= farthest_covered;
        if(read > 1.0f)
        {
            continue;
        }
        // The rectangle's size on the screen in texels of mip 0: a mip coarser than needed reads farther depths.
        const float width = (std::min(high.x, 1.0f) - std::max(low.x, -1.0f)) * 0.5f * float(pyramid.front().width);
        const float height = (std::min(high.y, 1.0f) - std::max(low.y, -1.0f)) * 0.5f * float(pyramid.front().height);
        const float finer_span = 0.5f * float((occlusion_texels - 1) << mip);
        is_finest = is_finest && (mip == 0 || finer_span < std::max(width, height) * 1.0001f);
        coarsest_read = std::max(coarsest_read, mip);
    }
    check(is_conservative, "a rectangle reads a depth no nearer than any pixel whose centre it holds, at odd mip sizes too");
    check(is_finest && coarsest_read > 1, "a rectangle is read at the finest mip where it spans no more texels than are read");
    // A plant inside one pixel is read at mip 0, the texel over it: row 7 from the top is above the middle.
    int mip = -1;
    const auto centre = pixel_centre(10, 7);
    const float one_pixel = read_occlusion_rectangle(pyramid, centre - math::vec2(0.01f), centre + math::vec2(0.01f), mip);
    check(mip == 0 && one_pixel == pyramid.front().at(5, 3), "a rectangle inside one pixel reads the texel over that pixel at mip 0");
    check_occlusion_lines("reads the pyramid", {
        "if(any(greaterThanEqual(_low, vec2_splat(1.0))) || any(lessThanEqual(_high, vec2_splat(-1.0))))",
        "vec2 texel_low = clamp(vec2(_low.x * 0.5 + 0.5, 0.5 - _high.y * 0.5) * size, vec2_splat(0.0), size);",
        "vec2 texel_high = clamp(vec2(_high.x * 0.5 + 0.5, 0.5 - _low.y * 0.5) * size, vec2_splat(0.0), size);",
        "#define OCCLUSION_TEXELS 8\n",
        "float largest = max(max(extent.x, extent.y) / float(OCCLUSION_TEXELS - 1), 1.0);",
        "int mip = int(ceil(log2(largest)));",
        "mip += largest > float(1 << mip) ? 1 : 0;",
        "ivec2 last_texel = last_pyramid_texel(size, mip);",
        "return max(ivec2(_size) >> _mip, ivec2(1, 1)) - ivec2(1, 1);",
        "ivec2 first = min(ivec2(texel_low * to_mip), last_texel);",
        "ivec2 last = min(ivec2(texel_high * to_mip), last_texel);",
        "return is_behind_texels(s_occlusion_pyramid, first, last, mip, _nearest);",
        "while(is_behind && at.y <= _last.y)",
        "is_behind = isDepthNearer(texelFetch(_pyramid, at, _mip).x, _depth);",
        "at = at.x < _last.x ? ivec2(at.x + 1, at.y) : ivec2(_first.x, at.y + 1);",
    });
}

/// What occlusion.sh takes a thing for on the screen.
struct screen_bounds
{
    math::vec2 low{0.0f};
    math::vec2 high{0.0f};
    float nearest = 0.0f;
    bool is_in_front = false;
};

/// That of a sphere (is_occluded), line by line as the shader does.
auto get_sphere_bounds(const math::mat4& view_proj, const math::vec3& center, float radius) -> screen_bounds
{
    const math::mat4 rows = math::transpose(view_proj);
    const math::vec4 clip = view_proj * math::vec4(center, 1.0f);
    math::vec4 reach;
    for(int i = 0; i < 4; ++i)
    {
        reach[i] = math::length(math::vec3(rows[i])) * radius;
    }
    const float near_w = clip.w - reach.w;
    const float far_w = clip.w + reach.w;
    screen_bounds bounds;
    bounds.is_in_front = near_w > 0.0f;
    if(bounds.is_in_front)
    {
        const math::vec4 least = clip - reach;
        const math::vec4 most = clip + reach;
        bounds.low = math::min(math::vec2(least) / near_w, math::vec2(least) / far_w);
        bounds.high = math::max(math::vec2(most) / near_w, math::vec2(most) / far_w);
        // Nearer is larger: the depth of a camera is reversed.
        bounds.nearest = std::max(std::max(least.z / near_w, most.z / near_w), std::max(least.z / far_w, most.z / far_w));
    }
    return bounds;
}

/// Checks that what occlusion.sh takes @p things for on the screen holds them. @p make_bounds makes one of them for a view-projection,
/// gives its screen_bounds and sets the function that gets points of it.
template<typename Make_bounds>
void check_screen_bounds(const std::string& things, Make_bounds&& make_bounds)
{
    // A reversed projection of a 90 degree view, turned somewhere.
    const math::mat4 projection = math::perspective_reversed_zo(math::radians(90.0f), 16.0f / 9.0f, 0.1f, 500.0f);
    const math::mat4 view_proj = projection * math::rotate(math::mat4(1.0f), 0.7f, math::normalize(math::vec3(0.3f, 1.0f, 0.2f)));
    bool holds_points = true;
    bool is_nearest = true;
    uint32_t in_front = 0;
    for(uint32_t sample = 0; sample < 2000; ++sample)
    {
        std::function<math::vec3()> get_point;
        const screen_bounds bounds = make_bounds(view_proj, get_point);
        if(!bounds.is_in_front)
        {
            continue;
        }
        ++in_front;
        for(uint32_t i = 0; i < 64; ++i)
        {
            const math::vec4 clip = view_proj * math::vec4(get_point(), 1.0f);
            const math::vec3 seen = math::vec3(clip) / clip.w;
            constexpr float rounding = 1.0e-4f;
            holds_points = holds_points && seen.x >= bounds.low.x - rounding && seen.y >= bounds.low.y - rounding &&
                           seen.x <= bounds.high.x + rounding && seen.y <= bounds.high.y + rounding;
            is_nearest = is_nearest && seen.z <= bounds.nearest * (1.0f + rounding);
        }
    }
    check(in_front > 200, "enough of the " + things + " lie in front of the eye");
    check(holds_points, "the rectangles " + things + " are tested in hold all of them on the screen");
    check(is_nearest, "no point of the " + things + " is nearer than the depth they are tested at");
}

void test_occlusion_sphere_bounds()
{
    std::mt19937 random(20261231u);
    std::uniform_real_distribution<float> unit(-1.0f, 1.0f);
    check_screen_bounds("spheres",
                        [&](const math::mat4& view_proj, std::function<math::vec3()>& get_point)
                        {
                            const math::vec3 center = math::vec3(unit(random), unit(random), unit(random)) * 60.0f;
                            const float radius = 0.05f + std::abs(unit(random)) * 6.0f;
                            get_point = [&random, &unit, center, radius]
                            {
                                const math::vec3 side(unit(random), unit(random), unit(random));
                                return center + math::normalize(side + math::vec3(1.0e-4f)) * radius;
                            };
                            return get_sphere_bounds(view_proj, center, radius);
                        });
    check_occlusion_lines("bounds a sphere", {
        "vec4 reach = u_occlusion[4] * _radius;",
        "float near_w = clip.w - reach.w;",
        "float far_w = clip.w + reach.w;",
        "vec2 low = min(least.xy / near_w, least.xy / far_w);",
        "vec2 high = max(most.xy / near_w, most.xy / far_w);",
        "float nearest = nearerDepth(nearerDepth(least.z / near_w, most.z / near_w), nearerDepth(least.z / far_w, most.z / far_w));",
    });
}

/// What is_box_occluded (occlusion.sh) takes the box that @p half_edges lead from @p center to the sides of for on the screen, line
/// by line as the shader does.
auto get_box_bounds(const math::mat4& view_proj, const math::vec3& center, const std::array<math::vec3, 3>& half_edges) -> screen_bounds
{
    const math::vec4 clip = view_proj * math::vec4(center, 1.0f);
    const math::vec4 x = view_proj * math::vec4(half_edges[0], 0.0f);
    const math::vec4 y = view_proj * math::vec4(half_edges[1], 0.0f);
    const math::vec4 z = view_proj * math::vec4(half_edges[2], 0.0f);
    screen_bounds bounds;
    bounds.is_in_front = clip.w - std::abs(x.w) - std::abs(y.w) - std::abs(z.w) > 0.0f;
    bounds.low = math::vec2(1.0e30f);
    bounds.high = math::vec2(-1.0e30f);
    for(int i = 0; bounds.is_in_front && i < 8; ++i)
    {
        const math::vec4 corner =
            clip + x * ((i & 1) != 0 ? 1.0f : -1.0f) + y * ((i & 2) != 0 ? 1.0f : -1.0f) + z * ((i & 4) != 0 ? 1.0f : -1.0f);
        const math::vec3 seen = math::vec3(corner) / corner.w;
        bounds.low = math::min(bounds.low, math::vec2(seen));
        bounds.high = math::max(bounds.high, math::vec2(seen));
        bounds.nearest = std::max(bounds.nearest, seen.z);
    }
    return bounds;
}

void test_occlusion_box_bounds()
{
    std::mt19937 random(20270101u);
    std::uniform_real_distribution<float> unit(-1.0f, 1.0f);
    const auto make_vector = [&]
    {
        return math::vec3(unit(random), unit(random), unit(random));
    };
    check_screen_bounds("boxes",
                        [&](const math::mat4& view_proj, std::function<math::vec3()>& get_point)
                        {
                            const math::vec3 center = make_vector() * 60.0f;
                            const std::array<math::vec3, 3> edges{make_vector() * 4.0f, make_vector() * 4.0f, make_vector() * 0.1f};
                            get_point = [&random, &unit, center, edges]
                            {
                                return center + edges[0] * unit(random) + edges[1] * unit(random) + edges[2] * unit(random);
                            };
                            return get_box_bounds(view_proj, center, edges);
                        });
    check_occlusion_lines("bounds a box", {
        "if(u_occlusion[6].z < 1.0 || clip.w - abs(x.w) - abs(y.w) - abs(z.w) <= 0.0)",
        "vec4 corner = clip + x * ((i & 1) != 0 ? 1.0 : -1.0) + y * ((i & 2) != 0 ? 1.0 : -1.0) + z * ((i & 4) != 0 ? 1.0 : -1.0);",
        "vec3 seen = corner.xyz / corner.w;",
        "low = min(low, seen.xy);",
        "high = max(high, seen.xy);",
        "nearest = nearerDepth(nearest, seen.z);",
    });
}

/// Rolling hills 192 by 128 metres with layer 1 painted fully over a 40 metre square at (70, 10), for the scatter.
auto make_scatter_terrain() -> std::shared_ptr<terrain_data>
{
    terrain_bake_input input;
    input.layout.sample_spacing = 1.0f;
    input.layout.tile_quads = 64;
    input.layout.tiles_x = 3;
    input.layout.tiles_z = 2;
    input.layout.height_min = -10.0f;
    input.layout.height_max = 50.0f;
    auto image = std::make_shared<terrain_image>();
    image->width = 97;
    image->height = 61;
    image->values.resize(size_t(image->width) * image->height);
    for(uint32_t y = 0; y < image->height; ++y)
    {
        for(uint32_t x = 0; x < image->width; ++x)
        {
            image->values[size_t(y) * image->width + x] =
                0.5f + 0.25f * std::sin(float(x) * 0.21f) * std::cos(float(y) * 0.17f) + 0.002f * float(x);
        }
    }
    image->key = 0x5ca77e4u;
    terrain_area all;
    all.min = math::vec2(0.0f);
    all.max = input.layout.get_size();
    terrain_heightmap_settings heights;
    heights.height_offset = 0.0f;
    heights.height_scale = 40.0f;
    input.modifiers.push_back(std::make_shared<terrain_heightmap_op>(image, all, heights));
    terrain_area square;
    square.min = math::vec2(70.0f, 10.0f);
    square.max = math::vec2(110.0f, 50.0f);
    terrain_paint_settings grass;
    grass.layer = 1;
    grass.falloff = 0.0f;
    input.modifiers.push_back(std::make_shared<terrain_paint_op>(nullptr, square, grass));
    return bake_terrain(input);
}

/// A source over every layer, @p density plants a square metre, as the generator reads a rule.
auto make_scatter_source(float density, uint32_t salt) -> foliage_scatter_source
{
    foliage_scatter_source source;
    source.layer = FOLIAGE_ANY_LAYER;
    source.density = density;
    source.salt = salt;
    source.flags = foliage_flag_generated;
    return source;
}

void test_select_type_bounds()
{
    // A clump whose coarser levels grow their blades past the full-detail level: its size is the full-detail box, the
    // sphere it is culled by holds every level about the same centre.
    const math::bbox detail(math::vec3(-0.3f, 0.0f, -0.3f), math::vec3(0.3f, 0.5f, 0.3f));
    const math::bbox every_level(math::vec3(-0.9f, -0.3f, -0.8f), math::vec3(0.6f, 1.2f, 0.6f));
    foliage_select_type type;
    type.set_bounds(detail, every_level);
    check(type.center == math::vec3(0.0f, 0.25f, 0.0f), "the plant is measured about the full-detail box's centre");
    check(type.get_interaction_half_size() == math::vec2(0.3f, 0.25f),
          "bodies reach into the full-detail box: its half width across the ground and its half height");
    const math::bbox off_axis(math::vec3(0.0f, 0.0f, -0.3f), math::vec3(0.6f, 0.5f, 0.3f));
    foliage_select_type side;
    side.set_bounds(off_axis, off_axis);
    check_near(side.get_interaction_half_size().x, 0.6f, 1e-6f,
               "a mesh off its origin is reached as far out as its far side, as the plant's centre stays on its axis");
    const math::bbox flat(math::vec3(-0.5f, 0.0f, -0.5f), math::vec3(0.5f, 0.0f, 0.5f));
    foliage_select_type pad;
    pad.set_bounds(flat, flat);
    check(pad.get_interaction_half_size() == math::vec2(0.5f, 0.0f),
          "a flat mesh is reached across its width and no higher than it lies");
    check(get_foliage_interaction_half_size(math::vec2(0.5f, 0.25f), 1.0f) == math::vec2(0.5f, 0.25f),
          "an upright plant is reached as its box stands");
    check_near(get_foliage_interaction_half_size(math::vec2(0.5f, 0.25f), std::cos(math::radians(30.0f))).y,
               std::cos(math::radians(30.0f)) * 0.25f + 0.5f * 0.5f,
               1e-6f,
               "a wide plant tilted 30 degrees on a slope is reached as high as its far side rises");
    check_near(type.radius, math::length(math::vec3(0.3f, 0.25f, 0.3f)), 1e-6f, "its size is the full-detail box's");
    check_near(type.cull_radius, math::length(math::vec3(0.9f, 0.95f, 0.8f)), 1e-6f,
               "it is culled by a sphere about that centre holding every level");
    check_near(type.get_reach(), type.get_cull_radius() + 0.25f, 1e-6f, "its vertices reach the cull sphere's far side from its origin");
    type.sway_margin = 0.4f;
    check_near(type.get_swaying_reach(), type.get_reach() + 0.4f, 1e-6f, "in the wind its boxes grow by the swing, as its sphere does");
    type.sway_margin = 0.0f;
    type.set_bounds(detail, detail);
    check(type.get_cull_radius() == type.radius, "a mesh whose levels grow nothing is culled by the sphere it is measured by");
    type.set_bounds(detail, math::bbox(math::vec3(-0.1f), math::vec3(0.1f)));
    check(type.get_cull_radius() == type.radius, "the cull sphere never shrinks below the full-detail one");
    foliage_select_type by_hand;
    by_hand.radius = 0.7f;
    check(by_hand.get_cull_radius() == 0.7f && by_hand.get_reach() == 0.7f, "a type filled by hand is culled by the sphere it is measured by");
    check(by_hand.get_interaction_half_size() == math::vec2(0.7f), "and bodies reach into that sphere");
#ifdef GI_TESTS_SHADER_DIR
    // A grown card above the full-detail top sways as the top does: within the margin the cull sphere grows by.
    const auto wind = read_text(std::string(GI_TESTS_SHADER_DIR) + "/foliage/foliage_wind.sh");
    check(wind.find("clamp(_share, 0.0, 1.0)") != std::string::npos,
          "the wind holds a vertex's height share at the full-detail level's top");
#endif
}

/// lighting.sh's EncodeGBufferSubsurfaceAlpha: the 8-bit alpha of the G-buffer's subsurface target.
auto encode_subsurface_alpha(float opacity, float foliage) -> uint8_t
{
    const float curve = 1.0f - std::sqrt(1.0f - std::clamp(opacity, 0.0f, 1.0f));
    const float steps = foliage > 0.5f ? 128.0f + std::floor(curve * 126.0f + 0.5f) : std::floor(curve * 127.0f + 0.5f);
    // The render target stores the nearest of its 256 levels.
    return uint8_t(std::floor(steps / 255.0f * 255.0f + 0.5f));
}

/// lighting.sh's DecodeGBufferSubsurfaceAlpha.
auto decode_subsurface_alpha(uint8_t stored, float& foliage) -> float
{
    const float steps = std::floor(float(stored) / 255.0f * 255.0f + 0.5f);
    foliage = steps >= 127.5f && steps <= 254.5f ? 1.0f : 0.0f;
    const float curve = foliage > 0.5f ? (steps - 128.0f) / 126.0f : std::min(steps, 127.0f) / 127.0f;
    const float remaining = 1.0f - curve;
    return 1.0f - remaining * remaining;
}

void test_foliage_shading_packing()
{
    // The subsurface target's alpha holds the opacity in 127 steps of 1 - sqrt(1 - opacity) and the Foliage shading
    // model above them.
    bool round_trips = true;
    for(const float model : {0.0f, 1.0f})
    {
        const int last = model > 0.5f ? 126 : 127;
        for(int step = 0; step <= last; ++step)
        {
            const float remaining = 1.0f - float(step) / float(last);
            const float opacity = 1.0f - remaining * remaining;
            float foliage = -1.0f;
            const float decoded = decode_subsurface_alpha(encode_subsurface_alpha(opacity, model), foliage);
            round_trips = round_trips && foliage == model && std::abs(decoded - opacity) < 1e-5f;
        }
    }
    check(round_trips, "every opacity step and both shading models survive the 8-bit target");
    float foliage = -1.0f;
    check(decode_subsurface_alpha(0, foliage) == 0.0f && foliage == 0.0f, "a target cleared to 0 reads Default Lit without opacity");
    check(decode_subsurface_alpha(255, foliage) == 1.0f && foliage == 0.0f,
          "a target cleared to 255 (the G-buffer's clear) reads Default Lit at an opacity of 1");
    check(std::abs(decode_subsurface_alpha(encode_subsurface_alpha(1.0f, 1.0f), foliage) - 1.0f) < 1e-6f && foliage == 1.0f,
          "a Foliage surface keeps an opacity of 1");
    // The steps are finest near an opacity of 1, where the subsurface shadow's density changes fastest.
    const float near_one = decode_subsurface_alpha(encode_subsurface_alpha(0.98f, 0.0f), foliage);
    check(std::abs(near_one - 0.98f) < 0.5f / 255.0f, "an opacity near 1 keeps its value finer than an 8-bit step");
#ifdef GI_TESTS_SHADER_DIR
    // The shaders pack as the mirror above does, and every reader decodes through lighting.sh.
    const std::string shaders = GI_TESTS_SHADER_DIR;
    const auto lighting = read_text(shaders + "/lighting.sh");
    const auto bake = read_text(shaders + "/foliage/fs_foliage_impostor_bake.eshader");
    check(lighting.find("#define GBUFFER_SUBSURFACE_ALPHA_STEPS 127.0") != std::string::npos &&
              lighting.find("#define GBUFFER_SUBSURFACE_FOLIAGE_BASE 128.0") != std::string::npos &&
              lighting.find("#define GBUFFER_SUBSURFACE_FOLIAGE_STEPS 126.0") != std::string::npos &&
              lighting.find("float curve = 1.0 - sqrt(1.0 - saturate(opacity));") != std::string::npos &&
              lighting.find("step(GBUFFER_SUBSURFACE_FOLIAGE_BASE - 0.5, steps) * step(steps, 254.5)") != std::string::npos &&
              lighting.find("EncodeGBufferSubsurfaceAlpha(data.subsurface_opacity, data.foliage)") != std::string::npos,
          "the G-buffer packs the opacity and the shading model as the mirror does");
    check(bake.find("DecodeGBufferSubsurfaceAlpha(subsurface.a).x") != std::string::npos,
          "the impostor bake stores the plain opacity, not the packed alpha its mips would blend");
#endif
}

void test_scatter_sources(rtti::context& ctx)
{
    auto& am = ctx.get_cached<asset_manager>();
    auto tree_type = std::make_shared<foliage_type>();
    tree_type->max_distance = 80.0f;
    tree_type->scale_range = math::vec2(0.5f, 2.0f);
    const auto tree = am.get_asset_from_instance<foliage_type>("engine:/embedded/foliage_test/scatter_tree.foliage", tree_type);
    const auto grass = am.get_asset_from_instance<foliage_type>("engine:/embedded/foliage_test/scatter_grass.foliage", std::make_shared<foliage_type>());
    const auto stray = am.get_asset_from_instance<foliage_type>("engine:/embedded/foliage_test/scatter_stray.foliage", std::make_shared<foliage_type>());
    std::vector<foliage_placement_rule> rules(6);
    for(auto& rule : rules)
    {
        rule.type = tree;
    }
    rules[0].every_layer = true;
    rules[0].density = 2.0f;
    rules[0].slope = frange_t(10.0f, 40.0f);
    rules[1].layer = 1;
    rules[1].density = 50.0f;
    rules[1].seed = 5;
    rules[2].layer = 4;
    rules[2].seed = 9;
    rules[3].density = 0.0f;
    rules[4].type = stray;
    rules[5].type = grass;
    rules[5].mode = foliage_placement_mode::around_camera;
    rules[5].layer = 1;
    rules[5].density = 300.0f;

    const std::vector<asset_handle<foliage_type>> palette = {tree};
    const foliage_type_resolver resolve = [&](const asset_handle<foliage_type>& handle) -> const foliage_type*
    {
        return handle.uid() == tree.uid() ? tree_type.get() : nullptr;
    };
    const auto sources = make_foliage_scatter_sources(rules, foliage_placement_mode::generated, resolve, palette, 2);
    require(sources.size() == 2, "only Generated rules with a density, on a layer the terrain has or every layer, of a palette type, scatter");
    check(sources[0].layer == FOLIAGE_ANY_LAYER && sources[0].type == 0 && std::abs(sources[0].density - 0.02f) < 1e-6f &&
              std::abs(sources[0].min_up - std::cos(math::radians(40.0f))) < 1e-5f &&
              std::abs(sources[0].max_up - std::cos(math::radians(10.0f))) < 1e-5f && sources[0].flags == foliage_flag_generated,
          "a rule on every layer keeps its slopes as cosines and its density per square metre, and flags its plants");
    check(sources[0].reach == 80.0f && sources[0].scale_range == math::vec2(0.5f, 2.0f), "a source takes its type's settings");
    check(sources[1].layer == 1 && sources[0].salt != sources[1].salt, "a rule grows on its layer, with a salt of its own");

    // A rule keeps its salt wherever it stands in the list and whatever its other settings, so editing one rule moves
    // none of its plants and none of the others'.
    std::vector<foliage_placement_rule> reordered = {rules[1], rules[2], rules[0]};
    reordered[0].density = 7.0f;
    reordered[0].slope = frange_t(0.0f, 20.0f);
    const auto moved = make_foliage_scatter_sources(reordered, foliage_placement_mode::generated, {}, palette, 2);
    require(moved.size() == 2, "the reordered rules scatter");
    check(moved[0].salt == sources[1].salt && moved[1].salt == sources[0].salt, "a rule's salt comes from its seed and type, not its place");
    // A copied rule grows its own plants.
    const std::vector<foliage_placement_rule> copied = {rules[0], rules[0]};
    const auto twins = make_foliage_scatter_sources(copied, foliage_placement_mode::generated, {}, palette, 2);
    check(twins.size() == 2 && twins[0].salt != twins[1].salt, "two rules alike in type and seed grow apart");
    // Clusters come from the seed alone: rules with the same seed share them, whatever their type.
    std::vector<foliage_placement_rule> grove = {rules[0], rules[0], rules[0]};
    grove[1].type = grass;
    grove[2].seed = 77;
    grove[1].outside_clusters = true;
    const auto grove_palette = make_foliage_scatter_palette(grove, foliage_placement_mode::generated, palette);
    const auto shared = make_foliage_scatter_sources(grove, foliage_placement_mode::generated, {}, grove_palette, 2);
    require(shared.size() == 3, "the grove's rules scatter");
    check(shared[0].cluster_salt == shared[1].cluster_salt && shared[0].salt != shared[1].salt &&
              shared[2].cluster_salt != shared[0].cluster_salt && shared[1].outside_clusters && !shared[0].outside_clusters,
          "rules with the same seed share their clusters but not their points, and a rule can grow outside its clusters");
    std::vector<foliage_placement_rule> resized = grove;
    resized[1].cluster_size = grove[0].cluster_size + 10.0f;
    const auto other_size = make_foliage_scatter_sources(resized, foliage_placement_mode::generated, {}, grove_palette, 2);
    check(other_size.size() == 3 && other_size[1].cluster_salt != other_size[0].cluster_salt,
          "rules of the same seed but another cluster size lay clusters of their own");
    // The rules' fingerprint, which rebuilds the rings around the cameras, follows Outside Clusters.
    foliage_component component;
    component.set_placement_rules(grove);
    const auto grove_key = component.get_placement_key();
    auto turned_out = grove;
    turned_out[0].outside_clusters = true;
    component.set_placement_rules(turned_out);
    check(component.get_placement_key() != grove_key, "turning a rule's Outside Clusters on changes the rules' fingerprint");

    // Around Camera rules: their own palette, each type once.
    const auto camera_palette = make_foliage_scatter_palette(rules, foliage_placement_mode::around_camera);
    require(camera_palette.size() == 1 && camera_palette[0].uid() == grass.uid(), "an Around Camera palette holds its rules' types");
    const auto around = make_foliage_scatter_sources(rules, foliage_placement_mode::around_camera, {}, camera_palette, 2);
    check(around.size() == 1 && around[0].flags == 0 && around[0].reach == FOLIAGE_DEFAULT_SCATTER_REACH,
          "an Around Camera rule's plants are not flagged as generated and reach the default distance without a type");

    // Values out of range come back in it.
    foliage_placement_rule wild;
    wild.density = 1e9f;
    wild.slope = frange_t(70.0f, -5.0f);
    wild.height = frange_t(1e9f, -1e9f);
    wild.cluster_cover = 3.0f;
    const auto tame = sanitize_foliage_placement_rule(wild);
    check(tame.density == FOLIAGE_MAX_RULE_DENSITY && tame.slope.min == 0.0f && tame.slope.max == 70.0f &&
              tame.height.min == -FOLIAGE_RULE_HEIGHT_LIMIT && tame.height.max == FOLIAGE_RULE_HEIGHT_LIMIT && tame.cluster_cover == 1.0f,
          "a rule's values are clamped and its ranges put in order");
}

void test_ground_sink()
{
    const math::vec3 origin(0.0f);
    const math::vec3 up(0.0f, 1.0f, 0.0f);
    const auto is_near = [](const hpp::optional<float>& depth, float expected, float tolerance)
    {
        return depth && std::abs(*depth - expected) < tolerance;
    };
    check(is_near(get_foliage_sink(0.2f, 1.0f, 2.0f, origin, up, up), 0.4f, 1e-5f), "on flat ground a plant sinks by Sink times its scale");
    const math::vec3 slope45 = math::normalize(math::vec3(1.0f, 1.0f, 0.0f));
    check(is_near(get_foliage_sink(0.0f, 1.5f, 1.0f, origin, up, slope45), 1.5f, 1e-4f), "on a 45 degree slope a base of radius r sinks by r more");
    check(is_near(get_foliage_sink(0.1f, 1.5f, 1.0f, origin, slope45, slope45), 0.1f, 1e-3f), "a plant standing square to the ground sinks by Sink alone");
    const math::vec3 wall = math::normalize(math::vec3(1.0f, 0.01f, 0.0f));
    const float capped = std::tan(math::radians(FOLIAGE_MAX_FIT_ANGLE));
    check(is_near(get_foliage_sink(0.0f, 1.0f, 1.0f, origin, up, wall), capped, 1e-3f),
          "ground steeper than the fit's limit sinks a plant as far as the limit does");
    const auto upside_down = get_foliage_sink(0.0f, 1.0f, 1.0f, origin, up, -up);
    check(upside_down && std::isfinite(*upside_down) && is_near(get_foliage_sink(std::nanf(""), -1.0f, 1.0f, origin, up, up), 0.0f, 1e-6f),
          "upside-down ground and values out of range give a finite depth");
    // A dome: flat at the top, falling away under the rim, which the normal alone does not see.
    const foliage_ground_sampler dome = [](const math::vec2& at) -> hpp::optional<float>
    {
        return -0.1f * math::length2(at);
    };
    check(is_near(get_foliage_sink(0.0f, 1.0f, 2.0f, origin, up, up, dome), 0.4f, 1e-4f),
          "on a dome a plant sinks as far as the ground falls under its base's rim");
    const foliage_ground_sampler ridge = [](const math::vec2& at) -> hpp::optional<float>
    {
        return -2.0f * std::abs(at.x);
    };
    check(!get_foliage_sink(0.0f, 1.0f, 1.0f, origin, up, up, ridge), "a sharp ridge under the base finds the plant no place");
    const foliage_ground_sampler cliff = [](const math::vec2& at) -> hpp::optional<float>
    {
        return at.x > 0.5f ? -100.0f : 0.0f;
    };
    check(!get_foliage_sink(0.0f, 1.0f, 1.0f, origin, up, up, cliff), "a drop under the rim finds the plant no place");
    check(is_near(get_foliage_sink(0.0f, 0.0f, 1.0f, origin, up, up, cliff), 0.0f, 1e-6f), "a plant without a base stands anywhere");
    const foliage_ground_sampler nowhere = [](const math::vec2&) -> hpp::optional<float>
    {
        return {};
    };
    check(is_near(get_foliage_sink(0.0f, 1.0f, 1.0f, origin, up, up, nowhere), 0.0f, 1e-6f), "rim points off the ground are skipped");
}

void test_scatter_cells()
{
    const auto data = make_scatter_terrain();
    require(data && data->is_complete(), "the scatter terrain bakes");

    // A source on layer 1 over the painted square: 40 x 40 metres at 4 plants a square metre.
    auto layer = make_scatter_source(4.0f, 11u);
    layer.layer = 1;
    const float cell = foliage_scatter_ring::CELL_SIZE;
    std::vector<foliage_placement> plants;
    bool inside_cells = true;
    for(int32_t z = int32_t(std::floor(10.0f / cell)); z <= int32_t(std::floor(49.9f / cell)); ++z)
    {
        for(int32_t x = int32_t(std::floor(70.0f / cell)); x <= int32_t(std::floor(109.9f / cell)); ++x)
        {
            const auto grown = generate_foliage_scatter_cell(*data, {layer}, 1, x, z, cell);
            for(const auto& plant : grown)
            {
                inside_cells = inside_cells && plant.position.x >= float(x) * cell && plant.position.x <= float(x + 1) * cell &&
                               plant.position.z >= float(z) * cell && plant.position.z <= float(z + 1) * cell;
            }
            plants.insert(plants.end(), grown.begin(), grown.end());
        }
    }
    check(inside_cells, "a cell's plants stand in the cell");
    const float expected = 4.0f * 40.0f * 40.0f;
    check(std::abs(float(plants.size()) - expected) < expected * 0.1f, "the plants come to the density over the painted ground: " + std::to_string(plants.size()));
    bool on_layer = true;
    bool on_ground = true;
    bool marked = true;
    for(const auto& plant : plants)
    {
        const math::vec2 at(plant.position.x, plant.position.z);
        on_layer = on_layer && data->sample_layer_weight(at, 1) > 0.0f;
        const auto height = data->sample_height(at);
        on_ground = on_ground && height && std::abs(*height - plant.position.y) < 1e-3f;
        marked = marked && (plant.id & FOLIAGE_GENERATED_ID_BIT) != 0;
    }
    check(on_layer && on_ground && marked, "every plant grows on its layer, on the ground, with a generated id");
    check(generate_foliage_scatter_cell(*data, {layer}, 1, 1, 1, cell).empty(), "ground without the layer grows nothing");
    const int32_t x = int32_t(80.0f / cell);
    const int32_t z = int32_t(20.0f / cell);
    const auto first = generate_foliage_scatter_cell(*data, {layer}, 1, x, z, cell);
    const auto again = generate_foliage_scatter_cell(*data, {layer}, 1, x, z, cell);
    bool same = again.size() == first.size() && !again.empty();
    for(size_t i = 0; same && i < again.size(); ++i)
    {
        same = again[i].position == first[i].position && again[i].id == first[i].id && again[i].yaw == first[i].yaw;
    }
    check(same, "a cell made again holds the same plants with the same ids");
    // A lower density scale keeps a part of the plants, never others.
    const auto half = generate_foliage_scatter_cell(*data, {layer}, 1, x, z, cell, 0.5f);
    std::set<uint32_t> full_ids;
    for(const auto& plant : first)
    {
        full_ids.insert(plant.id);
    }
    const bool is_part = std::all_of(half.begin(), half.end(), [&](const foliage_placement& plant) { return full_ids.count(plant.id) != 0; });
    check(is_part && half.size() > first.size() / 4 && half.size() < first.size() * 3 / 4,
          "half the density scale keeps about half the plants, all of them among the full scale's: " + std::to_string(half.size()));

    // Over the whole terrain.
    const auto anywhere = make_scatter_source(0.02f, 21u);
    const auto spread = generate_foliage_scatter(*data, {anywhere});
    const math::vec2 size = data->layout.get_size();
    const float total = 0.02f * size.x * size.y;
    check(std::abs(float(spread.size()) - total) < total * 0.15f, "a source on every layer spreads over the whole terrain: " + std::to_string(spread.size()));
    std::atomic<bool> go_on{false};
    std::atomic<bool> stop{true};
    check(generate_foliage_scatter(*data, {anywhere}, &go_on).size() == spread.size() &&
              generate_foliage_scatter(*data, {anywhere}, &stop).empty(),
          "a cancel flag left down grows every plant, one set grows none");
    check(std::abs(estimate_foliage_scatter_count(*data, {anywhere}) - double(total)) < 1.0, "the estimate is the density over the area");
    // Sources sharing a layer: each counts its own density over the layer's cover, sampled once.
    auto denser = layer;
    denser.density *= 3.0f;
    const double estimated_apart = estimate_foliage_scatter_count(*data, {layer}) + estimate_foliage_scatter_count(*data, {denser}) +
                                   estimate_foliage_scatter_count(*data, {anywhere});
    const double estimated_together = estimate_foliage_scatter_count(*data, {layer, anywhere, denser});
    check(std::abs(estimated_together - estimated_apart) <= estimated_apart * 1e-9,
          "the estimate of sources sharing a layer is the sum of theirs");

    // Heights: only between the bounds.
    auto low = make_scatter_source(0.2f, 31u);
    low.height = frange_t(-10.0f, 15.0f);
    const auto low_plants = generate_foliage_scatter(*data, {low});
    check(!low_plants.empty() && std::all_of(low_plants.begin(),
                                             low_plants.end(),
                                             [](const foliage_placement& plant)
                                             {
                                                 return plant.position.y >= -10.0f && plant.position.y <= 15.0f;
                                             }),
          "a height range keeps plants between its bounds");

    // Slopes: steep only.
    auto steep = make_scatter_source(0.2f, 41u);
    steep.max_up = std::cos(math::radians(20.0f));
    steep.min_up = 0.0f;
    const auto steep_plants = generate_foliage_scatter(*data, {steep});
    bool all_steep = true;
    for(const auto& plant : steep_plants)
    {
        all_steep = all_steep && data->sample_normal(math::vec2(plant.position.x, plant.position.z)).y <= std::cos(math::radians(20.0f)) + 1e-4f;
    }
    check(all_steep, "a slope range keeps plants on slopes in it: " + std::to_string(steep_plants.size()));

    // Base Radius: on a slope a plant sinks as far as the ground falls across its base, so the base's downhill edge
    // meets the ground.
    auto fitted = steep;
    fitted.base_radius = 0.8f;
    fitted.scale_range = math::vec2(0.5f, 2.0f);
    const auto fitted_plants = generate_foliage_scatter(*data, {fitted});
    bool sunk_by_slope = !fitted_plants.empty();
    bool edge_on_ground = !fitted_plants.empty();
    float worst_gap = 0.0f;
    for(const auto& plant : fitted_plants)
    {
        const math::vec2 at(plant.position.x, plant.position.z);
        const auto height = data->sample_height(at);
        const math::vec3 normal = data->sample_normal(at);
        const float tangent = std::sqrt(1.0f - normal.y * normal.y) / normal.y;
        const float depth = 0.8f * tangent * plant.scale;
        sunk_by_slope = sunk_by_slope && height && plant.position.y <= *height - depth + 1e-3f;
        // The downhill edge of the base, square to the upright plant.
        const math::vec2 downhill = math::normalize(math::vec2(normal.x, normal.z));
        const math::vec2 edge = at + downhill * (0.8f * plant.scale);
        const auto edge_height = data->sample_height(edge);
        if(!edge_height)
        {
            continue;
        }
        edge_on_ground = edge_on_ground && plant.position.y <= *edge_height + FOLIAGE_BASE_FIT_TOLERANCE * 0.8f * plant.scale + 1e-3f;
        worst_gap = std::max(worst_gap, plant.position.y - *edge_height);
    }
    check(sunk_by_slope, "a plant with a Base Radius sinks at least by the radius times the slope's tangent and its scale");
    check(edge_on_ground, "the downhill edge of a fitted plant's base does not float above the ground: " + std::to_string(worst_gap));

    // Clusters: a quarter of the ground, the rest bare.
    auto clustered = make_scatter_source(0.2f, 51u);
    clustered.cluster_size = 24.0f;
    clustered.cluster_cover = 0.25f;
    auto even = clustered;
    even.cluster_size = 0.0f;
    const auto clustered_plants = generate_foliage_scatter(*data, {clustered});
    const auto even_plants = generate_foliage_scatter(*data, {even});
    const float share = float(clustered_plants.size()) / float(std::max<size_t>(even_plants.size(), 1));
    check(share > 0.1f && share < 0.45f, "clusters covering a quarter of the ground hold about a quarter of the plants: " + std::to_string(share));

    // Outside its clusters a source grows exactly where it would not grow inside them.
    auto outside = clustered;
    outside.outside_clusters = true;
    const auto outside_plants = generate_foliage_scatter(*data, {outside});
    std::set<uint32_t> split_ids;
    for(const auto* part : {&clustered_plants, &outside_plants})
    {
        for(const auto& plant : *part)
        {
            split_ids.insert(plant.id);
        }
    }
    std::set<uint32_t> even_ids;
    for(const auto& plant : even_plants)
    {
        even_ids.insert(plant.id);
    }
    check(split_ids == even_ids && clustered_plants.size() + outside_plants.size() == even_plants.size(),
          "a source's plants inside and outside its clusters together make its even spread");

    // A lower cover keeps to the heart of a higher one's clusters.
    auto wider = clustered;
    wider.cluster_cover = 0.5f;
    const auto wider_plants = generate_foliage_scatter(*data, {wider});
    std::set<uint32_t> wider_ids;
    for(const auto& plant : wider_plants)
    {
        wider_ids.insert(plant.id);
    }
    const bool nests = std::all_of(clustered_plants.begin(),
                                   clustered_plants.end(),
                                   [&](const foliage_placement& plant)
                                   {
                                       return wider_ids.count(plant.id) != 0;
                                   });
    check(nests && wider_plants.size() > clustered_plants.size(), "a lower cluster cover keeps to the heart of a higher one's clusters");

    // Sources with the same cluster salt grow in the same clusters; with another, mostly elsewhere.
    const auto near_share = [](const std::vector<foliage_placement>& plants, const std::vector<foliage_placement>& others)
    {
        size_t close_by = 0;
        for(const auto& plant : plants)
        {
            const bool has_near = std::any_of(others.begin(),
                                              others.end(),
                                              [&](const foliage_placement& other)
                                              {
                                                  return math::length2(other.position - plant.position) < 16.0f;
                                              });
            close_by += has_near ? 1u : 0u;
        }
        return float(close_by) / float(std::max<size_t>(plants.size(), 1));
    };
    auto companion = clustered;
    companion.salt = 52u;
    auto stranger = companion;
    stranger.cluster_salt = clustered.cluster_salt + 1u;
    const auto companion_plants = generate_foliage_scatter(*data, {companion});
    const auto stranger_plants = generate_foliage_scatter(*data, {stranger});
    const float together = near_share(companion_plants, clustered_plants);
    const float apart = near_share(stranger_plants, clustered_plants);
    check(!companion_plants.empty() && together > 0.85f && apart < together - 0.3f,
          "sources sharing a cluster salt grow together: " + std::to_string(together) + " near, against " + std::to_string(apart));

    // Another salt grows elsewhere.
    const auto moved = generate_foliage_scatter(*data, {make_scatter_source(0.02f, 22u)});
    check(!moved.empty() && !spread.empty() && moved.front().position != spread.front().position, "another salt grows elsewhere");

    // A denser rule keeps a sparser one's plants where they were, and a narrower slope keeps a part of them.
    const auto plant_ids = [](const std::vector<foliage_placement>& plants)
    {
        std::map<uint32_t, math::vec3> ids;
        for(const auto& plant : plants)
        {
            ids.emplace(plant.id, plant.position);
        }
        return ids;
    };
    const auto is_kept = [](const std::map<uint32_t, math::vec3>& part, const std::map<uint32_t, math::vec3>& whole)
    {
        return std::all_of(part.begin(),
                           part.end(),
                           [&](const auto& plant)
                           {
                               const auto found = whole.find(plant.first);
                               return found != whole.end() && found->second == plant.second;
                           });
    };
    const auto sparse = plant_ids(generate_foliage_scatter(*data, {make_scatter_source(0.05f, 71u)}));
    const auto dense = plant_ids(generate_foliage_scatter(*data, {make_scatter_source(0.15f, 71u)}));
    check(!sparse.empty() && dense.size() > sparse.size() * 2 && is_kept(sparse, dense), "a denser rule keeps a sparser one's plants in place");
    auto narrow = make_scatter_source(0.15f, 71u);
    narrow.min_up = std::cos(math::radians(15.0f));
    const auto narrowed = plant_ids(generate_foliage_scatter(*data, {narrow}));
    check(!narrowed.empty() && narrowed.size() < dense.size() && is_kept(narrowed, dense), "a narrower slope keeps a part of the plants in place");
    // A Generate's ids are unique, and the same each time.
    const auto many = generate_foliage_scatter(*data, {make_scatter_source(0.3f, 81u), make_scatter_source(0.3f, 82u)});
    const auto again_many = generate_foliage_scatter(*data, {make_scatter_source(0.3f, 81u), make_scatter_source(0.3f, 82u)});
    std::set<uint32_t> unique_ids;
    bool same_ids = many.size() == again_many.size();
    for(size_t i = 0; i < many.size(); ++i)
    {
        unique_ids.insert(many[i].id);
        same_ids = same_ids && many[i].id == again_many[i].id;
    }
    check(unique_ids.size() == many.size() && same_ids, "a Generate's ids are unique and the same each time: " + std::to_string(many.size()));
}

/// Updates @p ring at @p focus until its jobs are done.
void settle_scatter_ring(foliage_scatter_ring& ring,
                         const std::shared_ptr<terrain_data>& data,
                         const std::shared_ptr<const std::vector<foliage_scatter_source>>& sources,
                         uint64_t key,
                         const math::vec2& focus,
                         tpp::thread_pool& pool)
{
    // A camera standing on the ground there.
    const math::vec3 eye(focus.x, data->sample_height(focus).value_or(0.0f) + 1.7f, focus.y);
    const auto start = std::chrono::steady_clock::now();
    do
    {
        uint32_t budget = 1000;
        ring.update(data, sources, key, 1.0f, eye, budget, pool);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    } while((ring.get_pending_count() > 0 || !ring.is_idle()) && std::chrono::steady_clock::now() - start < std::chrono::seconds(20));
    uint32_t budget = 1000;
    ring.update(data, sources, key, 1.0f, eye, budget, pool);
}

void test_scatter_ring(rtti::context& ctx)
{
    const auto data = make_scatter_terrain();
    require(data && data->is_complete(), "the scatter terrain bakes");
    auto& pool = *ctx.get_cached<threader>().pool;
    // Two sources over every layer, sorted farthest first: type 0 reaches 40 metres, type 1 16.
    auto reaching_far = make_scatter_source(0.5f, 61u);
    reaching_far.reach = 40.0f;
    reaching_far.type = 0;
    auto reaching_near = make_scatter_source(0.5f, 62u);
    reaching_near.reach = 16.0f;
    reaching_near.type = 1;
    const auto sources = std::make_shared<const std::vector<foliage_scatter_source>>(std::vector<foliage_scatter_source>{reaching_far, reaching_near});
    foliage_scatter_ring ring;
    const math::vec2 middle(96.0f, 64.0f);
    settle_scatter_ring(ring, data, sources, 1, middle, pool);
    const auto& store = *ring.get_store();
    const size_t near_count = store.get_instance_count();
    const auto get_ids = [&store]()
    {
        std::set<uint32_t> ids;
        for(size_t index = 0; index < store.get_cells().size(); ++index)
        {
            for(const auto& plant : store.decode_cell(index))
            {
                ids.insert(plant.id);
            }
        }
        return ids;
    };
    const auto home_ids = get_ids();
    check(ring.get_pending_count() == 0 && ring.is_idle() && near_count > 0, "the ring grows the cells around the camera");
    bool within = true;
    bool bands = true;
    const float cell = foliage_scatter_ring::CELL_SIZE;
    for(size_t index = 0; index < store.get_cells().size(); ++index)
    {
        for(const auto& plant : store.decode_cell(index))
        {
            const float distance = math::length(math::vec2(plant.position.x, plant.position.z) - middle);
            within = within && distance < 40.0f + 3.0f * cell;
            // A cell holds the nearer-reaching type only within its reach, a margin of cells around it.
            bands = bands && (plant.type == 0 || distance < 16.0f + 4.0f * cell);
        }
    }
    check(within, "the ring grows no cell past its farthest reach");
    check(bands, "a cell beyond a source's reach grows none of its plants");

    // Other sources: the cells drawn stay until their new contents arrive.
    uint32_t budget = 0;
    ring.update(data, sources, 2, 1.0f, math::vec3(middle.x, data->sample_height(middle).value_or(0.0f) + 1.7f, middle.y), budget, pool);
    check(store.get_instance_count() == near_count, "a new key keeps the cells drawn until their new contents arrive");
    settle_scatter_ring(ring, data, sources, 2, middle, pool);
    check(store.get_instance_count() == near_count, "the same sources under a new key grow the same plants");

    // A long trip: the store holds the cells within reach, not every cell it passed.
    const size_t home_cells = store.get_cells().size();
    for(int step = 0; step < 12; ++step)
    {
        settle_scatter_ring(ring, data, sources, 2, math::vec2(20.0f + float(step % 4) * 50.0f, 20.0f + float(step / 4) * 40.0f), pool);
    }
    check(store.get_cells().size() <= 2 * home_cells + 64, "the store does not grow with the distance travelled: " + std::to_string(store.get_cells().size()));
    // Back home: every plant grown there before grows again (cells made nearer on the way may hold more).
    settle_scatter_ring(ring, data, sources, 2, middle, pool);
    const auto back_ids = get_ids();
    check(std::includes(back_ids.begin(), back_ids.end(), home_ids.begin(), home_ids.end()), "cells the camera comes back to grow the same plants");

    // A camera high above the terrain is out of reach of every cell, and a reset drops them at once.
    settle_scatter_ring(ring, data, sources, 2, middle, pool);
    budget = 1000;
    ring.update(data, sources, 2, 1.0f, math::vec3(middle.x, 2000.0f, middle.y), budget, pool);
    check(store.get_instance_count() == 0 && ring.get_pending_count() == 0, "a camera far above the terrain drops every cell");
    settle_scatter_ring(ring, data, sources, 2, middle, pool);
    require(store.get_instance_count() > 0, "the cells grow again under the camera");
    ring.reset();
    check(store.get_instance_count() == 0 && store.get_cells().empty(), "a reset drops every cell");
}

/// A query of @p store around @p centre within @p radius, the @p limit nearest.
auto make_query(const math::vec3& centre, float radius, size_t limit, foliage_query_shape shape = foliage_query_shape::sphere)
    -> foliage_query_params
{
    foliage_query_params params;
    params.centre = centre;
    params.radius = radius;
    params.limit = limit;
    params.shape = shape;
    return params;
}

/// The plants of @p store, decoded, with the squared distance from @p centre in @p shape of each.
auto get_query_reference(const foliage_store& store, const math::mat4& world, const math::vec3& centre, foliage_query_shape shape)
    -> std::vector<std::pair<float, foliage_placement>>
{
    std::vector<std::pair<float, foliage_placement>> plants;
    for(size_t c = 0; c < store.get_cells().size(); ++c)
    {
        for(const auto& plant : store.decode_cell(c))
        {
            const math::vec3 offset = math::vec3(world * math::vec4(plant.position, 1.0f)) - centre;
            const float across = offset.x * offset.x + offset.z * offset.z;
            plants.emplace_back(shape == foliage_query_shape::column ? across : across + offset.y * offset.y, plant);
        }
    }
    return plants;
}

/// The plants of @p store a camera at @p eye of focal scale @p focal draws of @p types, by id.
auto get_drawn_ids(const foliage_store& store, const std::vector<foliage_select_type>& types, const math::vec3& eye, float focal)
    -> std::set<uint32_t>
{
    const auto infos = make_infos(store);
    foliage_select_input input;
    input.store = &store;
    input.cells = &infos;
    input.types = types;
    foliage_select_view view;
    view.eye = eye;
    view.focal = focal;
    foliage_selection selection;
    select_foliage(input, view, selection, false);
    const auto plants = flatten(store);
    std::set<uint32_t> ids;
    for(const auto& record : selection.records)
    {
        ids.insert(plants[get_foliage_record_index(record)].id);
    }
    return ids;
}

void test_scatter_ring_thinning(rtti::context& ctx)
{
    const auto data = make_scatter_terrain();
    require(data && data->is_complete(), "the scatter terrain bakes");
    auto& pool = *ctx.get_cached<threader>().pool;
    // Dense ground cover reaching 60 m whose plants (a 0.5 m sphere) thin from 15 m to their cull size at 60 m under a
    // focal scale of 1.5, keeping a fifth.
    foliage_type type;
    type.cull_screen_size = 0.0125f;
    type.thinning_screen_size = 0.05f;
    type.thinning_keep = 0.2f;
    foliage_select_type select;
    select.is_drawn = true;
    select.lods.prepare(type, 1);
    select.radius = 0.5f;
    const std::vector<foliage_select_type> types = {select};
    const float focal = 1.5f;
    auto source = make_scatter_source(2.0f, 71u);
    source.reach = 60.0f;
    source.type = 0;
    std::vector<foliage_scatter_source> thinning = {source};
    apply_foliage_scatter_thinning(thinning, types, focal, 1.0f);
    check_near(get_foliage_scatter_thinning_start(thinning), 15.0f, 1e-3f, "the source starts thinning where its largest plants do");
    check(get_foliage_scatter_thinning_start({source}) == std::numeric_limits<float>::max(), "a source that does not thin starts nowhere");
    check(get_foliage_scatter_thinning_limit(thinning[0], 10.0f) > 1.0f && get_foliage_scatter_thinning_limit(source, 50.0f) > 1.0f,
          "nearer than the start, or for a source that does not thin, every plant grows");
    check_near(get_foliage_scatter_thinning_limit(thinning[0], 60.0f), 0.2f * (1.0f + FOLIAGE_THINNING_FADE), 1e-4f,
               "at the cull size the plants kept and those dithering above them grow");

    // A thinned cell holds exactly the plants of the whole cell ranked below its limit.
    const auto whole = generate_foliage_scatter_cell(*data, thinning, 1, 10, 5, foliage_scatter_ring::CELL_SIZE);
    const auto thinned = generate_foliage_scatter_cell(*data, thinning, 1, 10, 5, foliage_scatter_ring::CELL_SIZE, 1.0f, 45.0f);
    const float limit = get_foliage_scatter_thinning_limit(thinning[0], 45.0f);
    std::set<uint32_t> expected;
    for(const auto& plant : whole)
    {
        if(foliage_thinning_rank(plant.id) < limit)
        {
            expected.insert(plant.id);
        }
    }
    std::set<uint32_t> got;
    for(const auto& plant : thinned)
    {
        got.insert(plant.id);
    }
    check(!whole.empty() && got == expected && thinned.size() < whole.size(),
          "a thinned cell grows exactly the plants ranked below its limit: " + std::to_string(thinned.size()) + " of " +
              std::to_string(whole.size()));

    // A ring grows fewer plants, and still every plant its camera draws, here and after coming 40 m closer to cells
    // it grew far away.
    const auto sources = std::make_shared<const std::vector<foliage_scatter_source>>(thinning);
    foliage_scatter_ring ring;
    for(const math::vec2 at : {math::vec2(96.0f, 64.0f), math::vec2(136.0f, 64.0f)})
    {
        settle_scatter_ring(ring, data, sources, 1, at, pool);
        const auto& store = *ring.get_store();
        foliage_store full;
        full.set_cell_size(foliage_scatter_ring::CELL_SIZE);
        for(const auto& cell : store.get_cells())
        {
            if(!cell.instances.empty())
            {
                full.set_cell(cell.x, cell.z, generate_foliage_scatter_cell(*data, thinning, 1, cell.x, cell.z, foliage_scatter_ring::CELL_SIZE));
            }
        }
        const math::vec3 eye(at.x, data->sample_height(at).value_or(0.0f) + 1.7f, at.y);
        const auto drawn = get_drawn_ids(store, types, eye, focal);
        const auto drawn_full = get_drawn_ids(full, types, eye, focal);
        check(!drawn.empty() && drawn == drawn_full, "the ring holds every plant its camera draws: " + std::to_string(drawn.size()) + " of " +
                                                       std::to_string(drawn_full.size()));
        check(store.get_instance_count() < full.get_instance_count(),
              "and grows fewer than all: " + std::to_string(store.get_instance_count()) + " of " + std::to_string(full.get_instance_count()));
    }
}

void test_query()
{
    const auto store = make_grid_store(40, 3.1f, 3);
    const math::mat4 identity(1.0f);
    const math::vec3 centre(40.0f, 0.0f, 50.0f);
    const float radius = 13.0f;
    // Every plant within the radius, found by walking them all. The ground rolls, so a column holds more than a sphere.
    size_t sphere_count = 0;
    size_t column_count = 0;
    for(const auto& item : get_query_reference(store, identity, centre, foliage_query_shape::sphere))
    {
        sphere_count += item.first <= radius * radius ? 1u : 0u;
    }
    for(const auto& item : get_query_reference(store, identity, centre, foliage_query_shape::column))
    {
        column_count += item.first <= radius * radius ? 1u : 0u;
    }
    const auto sphere = query_foliage(store, identity, make_query(centre, radius, 100000));
    const auto column = query_foliage(store, identity, make_query(centre, radius, 100000, foliage_query_shape::column));
    check(sphere.size() == sphere_count && column.size() == column_count && column_count > sphere_count && sphere_count > 0,
          "a query finds exactly the plants within its sphere or its column");

    // A limit keeps the nearest, nearest first.
    const auto nearest = query_foliage(store, identity, make_query(centre, radius, 5));
    bool ordered = nearest.size() == 5;
    for(size_t i = 0; ordered && i < nearest.size(); ++i)
    {
        ordered = math::length2(nearest[i].position - centre) <= math::length2(sphere.back().position - centre) &&
                  (i == 0 || math::length2(nearest[i - 1].position - centre) <= math::length2(nearest[i].position - centre)) &&
                  nearest[i].id == sphere[i].id;
    }
    check(ordered, "a query stops at its limit with the nearest plants, nearest first");
    check(query_foliage(store, identity, make_query(centre, radius, 0)).empty(), "a limit of 0 finds nothing");

    // Every plant for a radius below 0 or not finite, without walking the grid places such a radius covers.
    check(query_foliage(store, identity, make_query(centre, -1.0f, 100000)).size() == store.get_instance_count(),
          "a radius below 0 finds every plant");
    check(query_foliage(store, identity, make_query(centre, std::numeric_limits<float>::infinity(), 100000)).size() ==
              store.get_instance_count(),
          "an infinite radius finds every plant");
    check(query_foliage(store, identity, make_query(centre, 1.0e9f, 100000)).size() == store.get_instance_count() &&
              foliage_cells_near(store, centre, 1.0e9f).size() == store.get_cells().size(),
          "a radius far past the store reads each held cell once");
    check(query_foliage(store, identity, make_query(math::vec3(std::nanf(""), 0.0f, 0.0f), radius, 10)).empty() &&
              foliage_cells_near(store, math::vec3(std::nanf(""), 0.0f, 0.0f), radius).empty(),
          "a centre that is not finite finds nothing");

    // A few cells far apart: a circle wider than the store tests each held cell and keeps the ones it meets.
    foliage_store sparse;
    std::vector<foliage_placement> far_apart{make_plant(math::vec3(5.0f, 0.0f, 5.0f)),
                                             make_plant(math::vec3(5000.0f, 0.0f, 5.0f)),
                                             make_plant(math::vec3(5.0f, 0.0f, 5000.0f)),
                                             make_plant(math::vec3(-5000.0f, 0.0f, -5000.0f))};
    sparse.add(far_apart);
    const auto wide = foliage_cells_near(sparse, math::vec3(0.0f), 5100.0f);
    check(sparse.get_cells().size() == 4 && wide.size() == 3, "a circle wider than the store keeps the held cells it meets");
    check(query_foliage(sparse, identity, make_query(math::vec3(0.0f), 5100.0f, 10)).size() == 3,
          "a circle wider than the store finds the plants within it");

    // Plants at the same distance come lower id first, whatever cells they are in.
    foliage_store ring;
    std::vector<foliage_placement> around{make_plant(math::vec3(10.0f, 0.0f, 0.0f)),
                                          make_plant(math::vec3(-10.0f, 0.0f, 0.0f)),
                                          make_plant(math::vec3(0.0f, 0.0f, 10.0f)),
                                          make_plant(math::vec3(0.0f, 0.0f, -10.0f))};
    ring.add(around);
    const auto tied = query_foliage(ring, identity, make_query(math::vec3(0.0f), 20.0f, 4));
    bool by_id = tied.size() == 4;
    for(size_t i = 1; by_id && i < tied.size(); ++i)
    {
        by_id = tied[i - 1].id < tied[i].id;
    }
    check(by_id, "plants at the same distance come lower id first");

    // A type, a density and hidden ids leave plants out, as the draw does.
    auto of_type = make_query(centre, radius, 100000);
    of_type.type = 1;
    const auto typed = query_foliage(store, identity, of_type);
    const bool only_type = !typed.empty() && std::all_of(typed.begin(),
                                                         typed.end(),
                                                         [](const foliage_world_instance& plant)
                                                         {
                                                             return plant.type == 1;
                                                         });
    check(only_type && typed.size() < sphere.size(), "a type filter finds only that type");
    auto thinned = make_query(centre, radius, 100000);
    thinned.density = 0.5f;
    const auto kept = query_foliage(store, identity, thinned);
    const bool thinned_right = std::all_of(kept.begin(),
                                           kept.end(),
                                           [](const foliage_world_instance& plant)
                                           {
                                               return foliage_thinning_rank(plant.id) < 0.5f;
                                           });
    check(thinned_right && !kept.empty() && kept.size() < sphere.size(), "a density below 1 leaves out the plants it thins");
    std::unordered_set<uint32_t> hidden{sphere.front().id};
    auto unhidden = make_query(centre, radius, 1);
    unhidden.hidden = &hidden;
    const auto shown = query_foliage(store, identity, unhidden);
    check(shown.size() == 1 && shown.front().id == sphere[1].id, "a hidden plant is not found, and the next nearest takes its place");

    // A moved and scaled component: the plants are found where they stand in the world.
    const math::mat4 world = math::translate(math::mat4(1.0f), math::vec3(100.0f, 5.0f, -20.0f)) * math::scale(math::mat4(1.0f), math::vec3(2.0f));
    const auto moved = query_foliage(store, world, make_query(math::vec3(world * math::vec4(centre, 1.0f)), radius * 2.0f, 100000));
    bool where = moved.size() == sphere_count;
    for(const auto& plant : moved)
    {
        where = where && math::length(plant.position - math::vec3(world * math::vec4(centre, 1.0f))) <= radius * 2.0f + 1e-3f &&
                std::abs(plant.scale - 2.0f) < 1e-3f;
    }
    check(where, "a moved and scaled component's plants are found in world space at their world scale");

    // A turned component scaled unevenly: the query finds what a walk over every plant finds, and each plant's turn
    // carries its up axis.
    const math::mat4 turned = math::translate(math::mat4(1.0f), math::vec3(-30.0f, 2.0f, 12.0f)) *
                              math::rotate(math::mat4(1.0f), 0.7f, math::vec3(0.0f, 1.0f, 0.0f)) *
                              math::scale(math::mat4(1.0f), math::vec3(3.0f, 0.5f, 1.5f));
    const math::vec3 turned_centre = math::vec3(turned * math::vec4(centre, 1.0f));
    for(const auto shape : {foliage_query_shape::sphere, foliage_query_shape::column})
    {
        size_t expected = 0;
        for(const auto& item : get_query_reference(store, turned, turned_centre, shape))
        {
            expected += item.first <= 20.0f * 20.0f ? 1u : 0u;
        }
        const auto found = query_foliage(store, turned, make_query(turned_centre, 20.0f, 100000, shape));
        bool upright = !found.empty();
        for(const auto& plant : found)
        {
            upright = upright && math::length(plant.rotation * math::vec3(0.0f, 1.0f, 0.0f) - plant.up) < 1e-3f;
        }
        check(found.size() == expected && expected > 0 && upright,
              "a turned, unevenly scaled component's plants are found as a walk over every plant finds them");
    }

    // A component turned under a stretched parent: between its axes it is narrower than along either, and the query
    // still reaches every plant a walk finds.
    const math::mat4 slanted_world = math::scale(math::mat4(1.0f), math::vec3(4.0f, 3.0f, 0.5f)) *
                                     math::rotate(math::mat4(1.0f), 0.785f, math::vec3(0.0f, 1.0f, 0.0f));
    const math::vec3 slanted_centre = math::vec3(slanted_world * math::vec4(centre, 1.0f));
    for(const auto shape : {foliage_query_shape::sphere, foliage_query_shape::column})
    {
        size_t expected = 0;
        for(const auto& item : get_query_reference(store, slanted_world, slanted_centre, shape))
        {
            expected += item.first <= 20.0f * 20.0f ? 1u : 0u;
        }
        const auto found = query_foliage(store, slanted_world, make_query(slanted_centre, 20.0f, 100000, shape));
        check(found.size() == expected && expected > 0,
              "a component turned under a stretched parent gives every plant a walk finds: " + std::to_string(found.size()) + " of " +
                  std::to_string(expected));
    }

    // A tilted component: a world column slants through its cells, and still finds every plant a walk finds.
    const math::mat4 tilted = math::rotate(math::mat4(1.0f), 1.2f, math::vec3(1.0f, 0.0f, 0.0f));
    const math::vec3 tilted_centre = math::vec3(tilted * math::vec4(centre, 1.0f));
    size_t tilted_expected = 0;
    for(const auto& item : get_query_reference(store, tilted, tilted_centre, foliage_query_shape::column))
    {
        tilted_expected += item.first <= 15.0f * 15.0f ? 1u : 0u;
    }
    const auto slanted = query_foliage(store, tilted, make_query(tilted_centre, 15.0f, 100000, foliage_query_shape::column));
    check(slanted.size() == tilted_expected && tilted_expected > 0, "a tilted component's plants are found in a world column");

    // A mirroring world: the plants keep their up axis and their turn is a proper rotation.
    const math::mat4 mirror = math::scale(math::mat4(1.0f), math::vec3(-1.0f, 1.0f, 1.0f));
    const auto mirrored = query_foliage(store, mirror, make_query(math::vec3(mirror * math::vec4(centre, 1.0f)), radius, 100000));
    bool proper = mirrored.size() == sphere_count;
    for(const auto& plant : mirrored)
    {
        const math::vec3 up = plant.rotation * math::vec3(0.0f, 1.0f, 0.0f);
        proper = proper && std::abs(math::length(plant.rotation) - 1.0f) < 1e-3f && math::length(up - plant.up) < 1e-3f &&
                 up.y > 0.99f;
    }
    check(proper, "a mirroring component's plants stand upright with a proper turn");
}

/// A plant a ray query should find, by a walk over every plant in world space: its id and where the ray enters its
/// sphere.
struct ray_reference
{
    uint32_t id = 0;
    float distance = 0.0f;
};

/**
 * @brief The plants of @p store under @p world, a world that scales evenly by @p world_scale, whose spheres the ray of
 * @p params meets within its reach, nearest entry first: each sphere taken to the world on its own.
 */
auto get_ray_reference(const foliage_store& store, const math::mat4& world, float world_scale, const foliage_ray_params& params)
    -> std::vector<ray_reference>
{
    std::vector<ray_reference> found;
    for(const auto& plant : flatten(store))
    {
        const bool is_kept = plant.type < params.spheres.size() && params.spheres[plant.type].radius >= 0.0f &&
                             (params.density >= 1.0f || foliage_thinning_rank(plant.id) < params.density) &&
                             (params.hidden == nullptr || params.hidden->count(plant.id) == 0);
        if(!is_kept)
        {
            continue;
        }
        const auto& sphere = params.spheres[plant.type];
        const auto item = foliage_to_world(world, plant);
        const math::vec3 center = math::vec3(get_foliage_plant_matrix(item) * math::vec4(sphere.center, 1.0f));
        const float radius = sphere.radius * plant.scale * world_scale;
        const math::vec3 to_center = params.origin - center;
        const float b = math::dot(params.direction, to_center);
        const float c = math::dot(to_center, to_center) - radius * radius;
        const float discriminant = b * b - c;
        if(discriminant < 0.0f || -b + std::sqrt(discriminant) < 0.0f)
        {
            continue;
        }
        const float distance = std::max(-b - std::sqrt(discriminant), 0.0f);
        if(distance <= params.max_distance)
        {
            found.push_back({plant.id, distance});
        }
    }
    std::sort(found.begin(),
              found.end(),
              [](const ray_reference& a, const ray_reference& b)
              {
                  return a.distance < b.distance || (a.distance == b.distance && a.id < b.id);
              });
    return found;
}

/// Whether @p found names the plants of @p expected in its order, each entered at its distance within @p tolerance.
auto is_same_ray_answer(const std::vector<foliage_ray_candidate>& found, const std::vector<ray_reference>& expected, float tolerance)
    -> bool
{
    if(found.size() != expected.size())
    {
        return false;
    }
    for(size_t i = 0; i < found.size(); ++i)
    {
        // Two plants entered at nearly the same distance may come either way round, by float error.
        const bool is_same = found[i].plant.id == expected[i].id ||
                             (i + 1 < found.size() && found[i].plant.id == expected[i + 1].id &&
                              std::abs(expected[i + 1].distance - expected[i].distance) <= tolerance) ||
                             (i > 0 && found[i].plant.id == expected[i - 1].id &&
                              std::abs(expected[i - 1].distance - expected[i].distance) <= tolerance);
        if(!is_same || std::abs(found[i].distance - expected[i].distance) > tolerance ||
           (i > 0 && found[i - 1].distance > found[i].distance))
        {
            return false;
        }
    }
    return true;
}

/// A store of a @p count by @p count grid of plants @p spacing metres apart, of @p types types, each at its own scale
/// (0.5 to 2.9), leaning its own way and turned its own way.
auto make_varied_store(int count, float spacing, uint16_t types) -> foliage_store
{
    foliage_store store;
    std::vector<foliage_placement> plants;
    for(int z = 0; z < count; ++z)
    {
        for(int x = 0; x < count; ++x)
        {
            const int i = z * count + x;
            auto plant = make_plant(math::vec3(float(x) * spacing, std::sin(float(x) * 0.15f) * 3.0f, float(z) * spacing),
                                    float(i) * 0.7f,
                                    0.5f + float(i % 7) * 0.4f,
                                    uint16_t(i % types));
            plant.up = math::normalize(math::vec3(std::sin(float(i)) * 0.3f, 1.0f, std::cos(float(i) * 1.3f) * 0.3f));
            plants.push_back(plant);
        }
    }
    store.add(plants);
    return store;
}

/// Where plant @p id lies in @p store: its cell's index and its index there.
auto find_plant_place(const foliage_store& store, uint32_t id) -> hpp::optional<std::pair<size_t, size_t>>
{
    for(size_t cell = 0; cell < store.get_cells().size(); ++cell)
    {
        const auto& instances = store.get_cells()[cell].instances;
        for(size_t index = 0; index < instances.size(); ++index)
        {
            if(instances[index].id == id)
            {
                return std::make_pair(cell, index);
            }
        }
    }
    return {};
}

/// How many plants of @p store have id @p id.
auto count_plant_id(const foliage_store& store, uint32_t id) -> size_t
{
    const auto plants = flatten(store);
    return size_t(std::count_if(plants.begin(),
                                plants.end(),
                                [id](const foliage_placement& plant)
                                {
                                    return plant.id == id;
                                }));
}

void test_ray_query()
{
    const auto store = make_varied_store(40, 3.1f, 3);
    const math::mat4 identity(1.0f);
    foliage_ray_params params;
    // A shallow ray down through the plants, on through the ground beneath them.
    params.origin = math::vec3(5.0f, 8.0f, 5.0f);
    params.direction = math::normalize(math::vec3(1.0f, -0.25f, 0.7f));
    // Types 0 and 1 have spheres; type 2's mesh has not loaded.
    params.spheres = {{math::vec3(0.0f, 1.5f, 0.0f), 1.6f}, {math::vec3(0.3f, 4.0f, -0.2f), 2.5f}, {}};
    const auto expected = get_ray_reference(store, identity, 1.0f, params);
    const auto found = query_foliage_ray(store, identity, params);
    check(expected.size() >= 2 && is_same_ray_answer(found, expected, 1e-3f),
          "a ray query finds exactly the plants whose spheres the ray meets, nearest entry first");
    require(found.size() >= 2, "the ray meets at least two plants, which the cases below start from");
    bool has_matrix = !found.empty();
    for(const auto& candidate : found)
    {
        const math::mat4 expected = get_foliage_plant_matrix(foliage_to_world(identity, candidate.plant));
        for(int column = 0; column < 4; ++column)
        {
            has_matrix = has_matrix && math::length(candidate.matrix[column] - expected[column]) < 1e-4f;
        }
    }
    check(has_matrix, "a ray query gives each plant's world matrix as it is drawn: its place, lean, turn and scale");
    check(std::none_of(found.begin(),
                       found.end(),
                       [](const foliage_ray_candidate& candidate)
                       {
                           return candidate.plant.type == 2;
                       }),
          "a type without a sphere is left out");

    // The reach stops the query, and a ray pointing away or along nothing finds nothing.
    auto shorter = params;
    shorter.max_distance = expected.size() >= 2 ? (expected.front().distance + expected.back().distance) * 0.5f : 0.0f;
    const auto reached = query_foliage_ray(store, identity, shorter);
    check(!reached.empty() && reached.size() < found.size() &&
              is_same_ray_answer(reached, get_ray_reference(store, identity, 1.0f, shorter), 1e-3f),
          "a ray query stops at its reach");
    auto away = params;
    away.origin.y = 100.0f;
    away.direction = math::vec3(0.0f, 1.0f, 0.0f);
    check(query_foliage_ray(store, identity, away).empty(), "a ray pointing away from the plants finds none");
    auto nothing = params;
    nothing.direction = math::vec3(0.0f);
    auto lost = params;
    lost.origin = math::vec3(std::nanf(""), 0.0f, 0.0f);
    check(query_foliage_ray(store, identity, nothing).empty() && query_foliage_ray(store, identity, lost).empty(),
          "a ray with no direction or an origin that is not finite finds nothing");
    auto fewer = params;
    fewer.spheres.resize(1);
    const auto first_type = query_foliage_ray(store, identity, fewer);
    check(!first_type.empty() && std::all_of(first_type.begin(),
                                             first_type.end(),
                                             [](const foliage_ray_candidate& candidate)
                                             {
                                                 return candidate.plant.type == 0;
                                             }),
          "a plant of a type past the spheres given is left out");

    // A ray that starts inside a plant's sphere enters it at once.
    const auto& target = found.front().plant;
    auto inside = params;
    inside.origin = math::vec3(found.front().matrix * math::vec4(params.spheres[target.type].center, 1.0f));
    const auto from_inside = query_foliage_ray(store, identity, inside);
    check(!from_inside.empty() && from_inside.front().distance == 0.0f &&
              std::any_of(from_inside.begin(),
                          from_inside.end(),
                          [&](const foliage_ray_candidate& candidate)
                          {
                              return candidate.plant.id == target.id && candidate.distance == 0.0f;
                          }),
          "a ray that starts inside a plant's sphere enters it at 0");

    // A density and hidden ids leave plants out, as the draw does.
    auto thinned = params;
    thinned.density = 0.5f;
    const auto kept = query_foliage_ray(store, identity, thinned);
    check(!kept.empty() && kept.size() < found.size() && is_same_ray_answer(kept, get_ray_reference(store, identity, 1.0f, thinned), 1e-3f),
          "a ray query leaves out the plants a density below 1 thins");
    std::unordered_set<uint32_t> hidden{found.front().plant.id};
    auto unhidden = params;
    unhidden.hidden = &hidden;
    const auto shown = query_foliage_ray(store, identity, unhidden);
    check(shown.size() + 1 == found.size() && shown.front().plant.id == found[1].plant.id,
          "a hidden plant is left out, and the next nearest comes first");

    // A moved and scaled component: the plants are met where they stand, at distances along the world ray.
    const math::mat4 world = math::translate(math::mat4(1.0f), math::vec3(100.0f, 5.0f, -20.0f)) * math::scale(math::mat4(1.0f), math::vec3(2.0f));
    auto moved = params;
    moved.origin = math::vec3(world * math::vec4(params.origin, 1.0f));
    const auto moved_found = query_foliage_ray(store, world, moved);
    check(is_same_ray_answer(moved_found, get_ray_reference(store, world, 2.0f, moved), 2e-3f) && !moved_found.empty(),
          "a moved and scaled component's plants are met in the world, at world distances");

    // A large plant reaches far past its cell's box: a ray through its crown alone, high over the box, still meets it.
    foliage_store tall;
    std::vector<foliage_placement> one_tree{make_plant(math::vec3(16.0f, 0.0f, 16.0f), 0.0f, 10.0f)};
    tall.add(one_tree);
    foliage_ray_params crown;
    crown.origin = math::vec3(-100.0f, 40.0f, 16.0f);
    crown.direction = math::vec3(1.0f, 0.0f, 0.0f);
    crown.spheres = {{math::vec3(0.0f, 4.0f, 0.0f), 1.0f}};
    const auto crowned = query_foliage_ray(tall, identity, crown);
    check(crowned.size() == 1 && std::abs(crowned.front().distance - 106.0f) < 1e-3f,
          "a ray through a large plant's crown, far above its cell's box, meets it");

    // Far down the ray a small plant is still met exactly: just inside its sphere, and just outside.
    foliage_store blade_store;
    std::vector<foliage_placement> one_blade{make_plant(math::vec3(16.0f, 0.0f, 16.0f), 0.0f, 0.3f)};
    blade_store.add(one_blade);
    foliage_ray_params distant;
    distant.direction = math::vec3(1.0f, 0.0f, 0.0f);
    distant.spheres = {{math::vec3(0.0f, 1.0f, 0.0f), 1.0f}};
    distant.origin = math::vec3(16.0f - 5000.0f, 0.3f, 16.0f + 0.29f);
    const auto grazed = query_foliage_ray(blade_store, identity, distant);
    distant.origin.z = 16.0f + 0.31f;
    const auto passed = query_foliage_ray(blade_store, identity, distant);
    check(grazed.size() == 1 && std::abs(grazed.front().distance - (5000.0f - std::sqrt(0.09f - 0.0841f))) < 0.01f && passed.empty(),
          "a ray 5 km long meets a 0.3 m plant it grazes and misses one it passes by");
}

void test_plant_drawn()
{
    // 64 x 64 plants 4 m apart, each at its own scale and lean, in a component moved, turned and scaled, a camera at
    // one corner and no frustum: the plants are left out by distance, size, thinning, density and hiding alone.
    const auto store = make_varied_store(64, 4.0f, 2);
    const auto infos = make_infos(store);
    foliage_select_input input;
    input.store = &store;
    input.cells = &infos;
    input.world = math::translate(math::mat4(1.0f), math::vec3(40.0f, 3.0f, -25.0f)) *
                  math::rotate(math::mat4(1.0f), 0.4f, math::vec3(0.0f, 1.0f, 0.0f)) * math::scale(math::mat4(1.0f), math::vec3(1.5f));
    input.types = {make_select_type(4, 0.02f), make_select_type(3, 0.01f)};
    input.types[0].max_distance = 150.0f;
    foliage_type thinning;
    thinning.cull_screen_size = 0.01f;
    thinning.thinning_screen_size = 0.08f;
    thinning.thinning_keep = 0.3f;
    input.types[1].lods.prepare(thinning, 3);
    input.density = 0.8f;
    input.distance_scale = 1.2f;
    const auto plants = flatten(store);
    std::unordered_set<uint32_t> hidden{plants[100].id, plants[2000].id};
    input.hidden = &hidden;
    foliage_select_view view;
    view.eye = math::vec3(input.world * math::vec4(128.0f, 20.0f, -30.0f, 1.0f));
    view.focal = 1.0f / std::tan(math::radians(30.0f));
    foliage_selection selection;
    select_foliage(input, view, selection, false);
    std::set<uint32_t> drawn;
    for(const auto& record : selection.records)
    {
        drawn.insert(get_foliage_record_index(record));
    }
    size_t agree = 0;
    for(size_t i = 0; i < plants.size(); ++i)
    {
        agree += view_foliage_plant(input, plants[i], view.eye, view.focal).is_drawn == (drawn.count(uint32_t(i)) != 0) ? 1u : 0u;
    }
    check(!drawn.empty() && drawn.size() < plants.size() && agree == plants.size(),
          "a plant is drawn by view_foliage_plant exactly when select_foliage draws it");
    check(!view_foliage_plant(input, plants[100], view.eye, view.focal).is_drawn, "a hidden plant is not drawn");
    // A plant of the thinning type far enough to thin is drawn wider across its own x and z, as the shader widens it.
    bool widens = false;
    bool narrow_near = true;
    for(const auto& plant : plants)
    {
        const auto seen = view_foliage_plant(input, plant, view.eye, view.focal);
        if(!seen.is_drawn || plant.type != 1)
        {
            narrow_near = narrow_near && (plant.type != 0 || seen.widening == 1.0f);
            continue;
        }
        widens = widens || seen.widening > 1.01f;
    }
    const auto widened = get_foliage_widened_matrix(plants[5], 2.0f);
    const auto plain = get_foliage_placement_matrix(plants[5]);
    const bool widened_right = math::length(math::vec3(widened[0]) - 2.0f * math::vec3(plain[0])) < 1e-4f &&
                               math::length(math::vec3(widened[1]) - math::vec3(plain[1])) < 1e-4f &&
                               math::length(math::vec3(widened[2]) - 2.0f * math::vec3(plain[2])) < 1e-4f;
    check(widens && narrow_near && widened_right,
          "a thinning type's kept plants are drawn wider far away, across their own x and z alone; a type that thins none is not");
    // Every plant the view draws lies within the reach the cull's rule gives.
    const float reach = get_foliage_draw_reach(input, store.get_max_scale(), view.focal);
    bool within_reach = std::isfinite(reach) && reach > 0.0f;
    for(const auto index : drawn)
    {
        const math::vec3 base = math::vec3(input.world * math::vec4(plants[index].position, 1.0f));
        within_reach = within_reach && math::length(base - view.eye) <= reach + 20.0f;
    }
    check(within_reach, "every plant a view draws lies within the farthest its types are drawn");
    auto unloaded = input;
    unloaded.types[0].is_drawn = false;
    unloaded.types[1].is_drawn = false;
    check(!view_foliage_plant(unloaded, plants[1], view.eye, view.focal).is_drawn, "a plant of a type not drawn is not drawn");
}

void test_moved_and_regenerated()
{
    const uint32_t g = FOLIAGE_GENERATED_ID_BIT;
    const auto generated = [](uint32_t id, const math::vec3& position)
    {
        auto plant = make_plant(position);
        plant.id = id;
        plant.flags = foliage_flag_generated;
        return plant;
    };
    foliage_store store;
    std::vector<foliage_placement> plants{generated(g | 10u, math::vec3(1.0f, 0.0f, 1.0f)),
                                          generated(g | 11u, math::vec3(5.0f, 0.0f, 1.0f)),
                                          make_plant(math::vec3(9.0f, 0.0f, 1.0f))};
    plants.back().flags = foliage_flag_painted;
    store.add(plants);
    const uint32_t painted = plants.back().id;

    // A generated plant moved into another cell keeps its id, type and flags, and is recorded as moved.
    const auto place = find_plant_place(store, g | 10u);
    auto target = make_plant(math::vec3(40.0f, 0.5f, 3.0f), 1.0f, 2.0f, 5);
    target.up = math::normalize(math::vec3(0.2f, 1.0f, 0.0f));
    const auto landed = place ? store.move(place->first, place->second, target) : hpp::nullopt;
    require(landed.has_value(), "the generated plant moves");
    const auto after = store.decode(store.get_cells()[landed->first], store.get_cells()[landed->first].instances[landed->second]);
    check(landed && after.id == (g | 10u) && after.type == 0 && after.flags == foliage_flag_generated &&
              math::length(after.position - target.position) < 1e-3f && std::abs(after.scale - 2.0f) < 1e-3f &&
              math::length(after.up - target.up) < 0.02f && store.get_cell_coords(after.position) == std::make_pair(1, 0),
          "a moved plant keeps its id, type and flags, and stands where it was put");
    check(store.get_instance_count() == 3 && count_plant_id(store, g | 10u) == 1 && store.is_erased_generated(g | 10u),
          "a moved generated plant is not copied, and is recorded as moved by hand");
    const auto revision = store.get_revision();
    auto nowhere = target;
    nowhere.position.x = std::numeric_limits<float>::infinity();
    auto flat = target;
    flat.scale = 0.0f;
    auto beyond = target;
    beyond.position.x = 1.0e30f;
    check(!store.move(landed->first, landed->second, nowhere) && !store.move(landed->first, landed->second, flat) &&
              !store.move(landed->first, landed->second, beyond) && !store.move(store.get_cells().size(), 0, target) &&
              store.get_revision() == revision,
          "nothing moves to a place or a scale that is not a number above 0, past the cells' grid, or from where no plant is");
    auto huge = target;
    huge.scale = 1.0e9f;
    const auto grown_huge = store.move(landed->first, landed->second, huge);
    require(grown_huge.has_value(), "the plant is scaled up");
    check(grown_huge &&
              store.decode(store.get_cells()[grown_huge->first], store.get_cells()[grown_huge->first].instances[grown_huge->second]).scale ==
                  FOLIAGE_MAX_SCALE &&
              std::isfinite(store.get_max_scale()),
          "a scale past the largest a plant holds is held to it");
    auto tiny = target;
    tiny.scale = 1.0e-9f;
    const auto shrunk = store.move(grown_huge->first, grown_huge->second, tiny);
    require(shrunk.has_value(), "the plant is scaled down");
    check(shrunk && store.decode(store.get_cells()[shrunk->first], store.get_cells()[shrunk->first].instances[shrunk->second]).scale >=
                        FOLIAGE_MIN_SCALE * 0.99f,
          "a scale below the smallest a plant is scaled to is held to it, so it can be scaled back");
    const auto back = store.move(shrunk->first, shrunk->second, target);
    require(back.has_value(), "the plant is scaled back");
    check(std::abs(store.get_max_scale() - 2.0f) < 1e-3f, "the largest scale follows the plants: scaled up, it rises, and back down, it falls");
    {
        foliage_store sizes;
        std::vector<foliage_placement> mixed{make_plant(math::vec3(1.0f, 0.0f, 1.0f), 0.0f, 4.0f),
                                             make_plant(math::vec3(40.0f, 0.0f, 1.0f), 0.0f, 1.5f)};
        sizes.add(mixed);
        const uint32_t largest_id = mixed.front().id;
        sizes.remove(math::vec3(0.0f),
                     -1.0f,
                     [largest_id](const foliage_placement& plant)
                     {
                         return plant.id == largest_id;
                     });
        check(std::abs(sizes.get_max_scale() - 1.5f) < 1e-3f, "removing the largest plant lowers the largest scale to the next one's");
        sizes.remove_thinned_out(0.0001f);
        check(std::abs(sizes.get_max_scale() - 1.5f) < 1e-3f && sizes.get_instance_count() == 0,
              "a thinned store keeps the largest scale of the store it was thinned out of");
    }
    {
        // Many cells at one scale: a Generate that empties them all and grows smaller plants lowers it once, right.
        foliage_store field;
        std::vector<foliage_placement> grown_before;
        for(int i = 0; i < 2000; ++i)
        {
            grown_before.push_back(generated(g | uint32_t(1000 + i), math::vec3(float(i % 50) * 40.0f, 0.0f, float(i / 50) * 40.0f)));
        }
        auto painted_small = make_plant(math::vec3(5.0f, 0.0f, 5.0f), 0.0f, 0.5f);
        painted_small.flags = foliage_flag_painted;
        grown_before.push_back(painted_small);
        field.add(grown_before);
        const float before_generate = field.get_max_scale();
        std::vector<foliage_placement> grown_after{generated(g | 9000u, math::vec3(3.0f, 0.0f, 3.0f))};
        grown_after.front().scale = 0.75f;
        field.replace_generated(grown_after);
        check(before_generate == 1.0f && std::abs(field.get_max_scale() - 0.75f) < 1e-3f && field.get_instance_count() == 2,
              "a Generate that empties many cells at the largest scale leaves the largest scale of what is left");
    }

    // A move inside a cell whose box holds it leaves the other plants' bytes as they were.
    foliage_store neighbours;
    std::vector<foliage_placement> row{make_plant(math::vec3(2.0f, 0.0f, 2.0f), 0.3f),
                                       make_plant(math::vec3(6.0f, 1.0f, 2.0f), 0.6f),
                                       make_plant(math::vec3(10.0f, 0.5f, 2.0f), 0.9f)};
    neighbours.add(row);
    const auto bytes_before = neighbours.get_cells().front().instances;
    const auto middle = find_plant_place(neighbours, row[1].id);
    const auto shifted = middle ? neighbours.move(middle->first, middle->second, make_plant(math::vec3(7.0f, 0.5f, 3.0f), 0.6f))
                                : hpp::nullopt;
    bool others_kept = shifted.has_value() && neighbours.get_cells().size() == 1;
    for(const auto& instance : neighbours.get_cells().front().instances)
    {
        if(instance.id == row[1].id)
        {
            continue;
        }
        const auto same = std::find_if(bytes_before.begin(),
                                       bytes_before.end(),
                                       [&](const foliage_instance& old)
                                       {
                                           return old.id == instance.id;
                                       });
        others_kept = others_kept && same != bytes_before.end() && std::memcmp(&*same, &instance, sizeof(instance)) == 0;
    }
    check(others_kept, "a move inside a cell leaves the other plants' bytes as they were");
    // A lone plant turned in place keeps its id and its cell's id list: its cell compares as changed all the same.
    {
        foliage_store lone;
        std::vector<foliage_placement> single{make_plant(math::vec3(4.0f, 0.0f, 4.0f), 0.2f)};
        lone.add(single);
        const auto cell_before = lone.decode_cell(0);
        lone.move(0, 0, make_plant(math::vec3(4.0f, 0.0f, 4.0f), 1.4f));
        const auto cell_after = lone.decode_cell(0);
        check(cell_before.size() == 1 && cell_after.size() == 1 && cell_before.front().id == cell_after.front().id && cell_before != cell_after,
              "a plant turned in place keeps its id, and its cell's plants compare as changed");
    }
    {
        // One empty cell goes: the last cell takes its index, the other cells keep theirs and their bytes.
        // One add per plant, so the cells stand in this order: a single add makes its new cells in any order.
        foliage_store three;
        std::vector<uint32_t> ids;
        for(const float x : {4.0f, 36.0f, 68.0f})
        {
            std::vector<foliage_placement> plant{make_plant(math::vec3(x, 0.0f, 4.0f))};
            three.add(plant);
            ids.push_back(plant.front().id);
        }
        const uint32_t middle_id = ids[1];
        three.remove(math::vec3(0.0f),
                     -1.0f,
                     [middle_id](const foliage_placement& plant)
                     {
                         return plant.id == middle_id;
                     });
        const auto first_bytes = three.get_cells()[size_t(three.find_cell(0, 0))].instances;
        three.remove_cell_if_empty(0, 0);
        three.remove_cell_if_empty(1, 0);
        const int moved_cell = three.find_cell(2, 0);
        const bool moved_right = three.get_cells().size() == 2 && three.find_cell(1, 0) < 0 && moved_cell >= 0 &&
                                 three.get_cells()[size_t(moved_cell)].instances.front().cell == uint32_t(moved_cell) &&
                                 three.find_cell(0, 0) >= 0 &&
                                 std::memcmp(three.get_cells()[size_t(three.find_cell(0, 0))].instances.data(), first_bytes.data(),
                                             sizeof(foliage_instance)) == 0;
        check(moved_right, "an empty cell goes and the last cell takes its index; a cell that holds plants stays, its bytes kept");
    }
    // A height far off the cell's other plants would stretch the cell's box and coarsen their heights: refused.
    const auto moving = find_plant_place(neighbours, row[1].id);
    require(moving.has_value(), "the moved plant is in the store");
    const auto revision_before_far = neighbours.get_revision();
    const bool far_refused = !neighbours.move(moving->first, moving->second, make_plant(math::vec3(7.0f, 1000.0f, 3.0f), 0.6f)) &&
                             neighbours.get_revision() == revision_before_far;
    const auto lifted = neighbours.move(moving->first, moving->second, make_plant(math::vec3(7.0f, 50.0f, 3.0f), 0.6f));
    check(far_refused && lifted.has_value(),
          "a plant moves no farther above the other plants of its cell than four cells' width, and within it does");
    {
        // A plant that stands far above its cell's others already (painted on a tower) turns in place, and goes no
        // farther up.
        foliage_store tower;
        std::vector<foliage_placement> roof_and_ground{make_plant(math::vec3(3.0f, 0.0f, 3.0f)), make_plant(math::vec3(6.0f, 200.0f, 3.0f))};
        tower.add(roof_and_ground);
        const auto roof = find_plant_place(tower, roof_and_ground[1].id);
        require(roof.has_value(), "the roof plant is in the store");
        const auto turned = tower.move(roof->first, roof->second, make_plant(math::vec3(6.0f, 200.0f, 3.0f), 1.0f));
        require(turned.has_value(), "the roof plant turns in place");
        const bool higher_refused = !tower.move(turned->first, turned->second, make_plant(math::vec3(6.0f, 260.0f, 3.0f), 1.0f));
        const bool lower_allowed = tower.move(turned->first, turned->second, make_plant(math::vec3(6.0f, 150.0f, 3.0f), 1.0f)).has_value();
        check(higher_refused && lower_allowed, "a plant far off its cell's others turns in place and moves toward them, not farther out");
    }
    store.move(back->first, back->second, target);

    // Generate again: the moved plant stays where it was put and is not grown again; the others are replaced.
    const std::vector<foliage_placement> grown{generated(g | 10u, math::vec3(1.0f, 0.0f, 1.0f)),
                                               generated(g | 11u, math::vec3(6.0f, 0.0f, 1.0f)),
                                               generated(g | 12u, math::vec3(70.0f, 0.0f, 1.0f))};
    const auto cells = store.get_replaced_generated_cells(grown);
    check(cells == std::vector<std::pair<int32_t, int32_t>>{{0, 0}, {2, 0}},
          "a Generate changes the cells of the generated plants it takes out and of those it puts in, not the moved one's");
    check(store.replace_generated(grown) == 2, "the rules' plants come in, but the one moved by hand");
    const auto kept = find_plant_place(store, g | 10u);
    const auto kept_plant = kept ? store.decode(store.get_cells()[kept->first], store.get_cells()[kept->first].instances[kept->second])
                                 : foliage_placement{};
    const auto replaced = find_plant_place(store, g | 11u);
    check(kept && math::length(kept_plant.position - target.position) < 1e-3f && count_plant_id(store, g | 10u) == 1 && replaced &&
              std::abs(store.decode(store.get_cells()[replaced->first], store.get_cells()[replaced->first].instances[replaced->second]).position.x -
                       6.0f) < 1e-3f &&
              count_plant_id(store, g | 12u) == 1 && count_plant_id(store, painted) == 1 && store.get_instance_count() == 4,
          "the moved plant stays where it was put, the other generated plants are grown again, and painted ones stay");

    // Restored: the moved plant goes back where the rules place it.
    store.set_erased_generated({});
    check(store.replace_generated(grown) == 3 && count_plant_id(store, g | 10u) == 1 && store.get_instance_count() == 4,
          "with the record cleared, the moved plant grows again where the rules place it, once");
    const auto restored = find_plant_place(store, g | 10u);
    check(restored && math::length(store.decode(store.get_cells()[restored->first], store.get_cells()[restored->first].instances[restored->second])
                                       .position -
                                   math::vec3(1.0f, 0.0f, 1.0f)) < 1e-3f,
          "a restored plant stands where the rules place it");

    // A move the store cannot tell from where the plant stands (a turn below its yaw step) changes and records nothing.
    const auto at_rest = store.decode(store.get_cells()[restored->first], store.get_cells()[restored->first].instances[restored->second]);
    auto nudged = at_rest;
    nudged.yaw += FOLIAGE_YAW_STEP * 0.1f;
    const auto revision_at_rest = store.get_revision();
    bool changed = true;
    const auto unmoved = store.move(restored->first, restored->second, nudged, &changed);
    check(unmoved && *unmoved == *restored && !changed && !store.is_erased_generated(g | 10u) && store.get_revision() == revision_at_rest,
          "a move below the steps a store keeps changes nothing and records no generated plant as moved");
}

void test_plant_matrix()
{
    foliage_world_instance plant;
    plant.position = math::vec3(12.5f, -3.0f, 40.25f);
    plant.up = math::normalize(math::vec3(0.2f, 0.95f, -0.1f));
    plant.yaw = 1.1f;
    plant.scale = 2.5f;
    plant.rotation = math::normalize(math::quat_cast(foliage_rotation(plant.up, plant.yaw)));
    const math::mat4 matrix = get_foliage_plant_matrix(plant);
    check(math::length(math::vec3(matrix[3]) - plant.position) < 1e-5f &&
              math::length(math::vec3(matrix * math::vec4(0.0f, 1.0f, 0.0f, 0.0f)) - plant.up * plant.scale) < 1e-4f,
          "a plant's matrix stands it at its place, along its up axis, at its scale");
    const auto back = make_foliage_world_instance(matrix, 3);
    check(back.type == 3 && math::length(back.position - plant.position) < 1e-5f && math::length(back.up - plant.up) < 1e-4f &&
              std::abs(back.yaw - plant.yaw) < 1e-4f && std::abs(back.scale - plant.scale) < 1e-4f &&
              std::abs(math::dot(back.rotation, plant.rotation)) > 1.0f - 1e-6f,
          "a plant made from its matrix is the plant again");
    const auto uneven = make_foliage_world_instance(matrix * math::scale(math::mat4(1.0f), math::vec3(1.0f, 2.0f, 3.0f)), 0);
    check(std::abs(uneven.scale - plant.scale * 2.0f) < 1e-4f && math::length(uneven.up - plant.up) < 1e-4f,
          "a matrix scaled unevenly makes a plant of the mean of its axes' scales, standing as it did");
    const auto mirrored = make_foliage_world_instance(matrix * math::scale(math::mat4(1.0f), math::vec3(-1.0f, 1.0f, 1.0f)), 0);
    check(math::length(mirrored.up - plant.up) < 1e-4f && std::abs(math::length(mirrored.rotation) - 1.0f) < 1e-4f,
          "a mirroring matrix makes a plant with its up axis and a proper turn");
}

void test_wind()
{
    entt::registry registry;
    const math::vec3 eye(10.0f, 2.0f, -4.0f);
    const auto still = get_foliage_wind_field(registry, eye, 15.0f);
    check(!still.is_blowing && still.values[0].z == 0.0f && math::vec3(still.values[3]) == eye && still.shadow_distance == 15.0f,
          "a scene without a Wind holds still air");

    // An inactive Wind does not blow; the first active one does.
    const auto inactive = registry.create();
    registry.emplace<wind_component>(inactive).speed = 9.0f;
    check(!find_scene_wind(registry).is_blowing(), "an inactive Wind does not blow");
    const auto entity = registry.create();
    auto& wind = registry.emplace<wind_component>(entity);
    registry.emplace<active_component>(entity);
    wind.direction = 90.0f;
    wind.speed = 5.0f;
    wind.gust_strength = 0.25f;
    wind.gust_size = 20.0f;
    wind.turbulence = 0.75f;
    const auto field = get_foliage_wind_field(registry, eye, 15.0f);
    check(field.is_blowing && std::abs(field.values[0].x) < 1e-6f && std::abs(field.values[0].y - 1.0f) < 1e-6f &&
              std::abs(field.values[0].z - 0.5f) < 1e-6f,
          "the wind blows toward its direction with a strength of its speed over 10 metres a second");
    check(field.values[1].x == 0.25f && std::abs(field.values[1].y - 0.05f) < 1e-6f && field.values[1].z == 0.75f &&
              math::vec3(field.values[3]) == eye,
          "the gusts, their size, the turbulence and the camera reach the shader");

    // The clock and the gusts move with game time, wrap without a jump, and keep the frame before.
    advance_scene_winds(registry, 0.5f);
    check(std::abs(wind.clock - 0.5f) < 1e-6f && std::abs(wind.previous_clock) < 1e-6f, "the clock moves with game time");
    // A gust's travel is the same point of the noise every WIND_GUST_PERIOD: compared by the step it took.
    const math::vec2 step = wind.gust_offset - wind.previous_gust_offset;
    check(std::abs(wind.gust_offset.y - 5.0f * 0.5f / 20.0f) < 1e-5f && std::abs(step.y - 5.0f * 0.5f / 20.0f) < 1e-5f && std::abs(step.x) < 1e-5f,
          "the gusts roll downwind at the wind's speed, in gust sizes");
    advance_scene_winds(registry, 0.0f);
    check(wind.clock == wind.previous_clock && wind.gust_offset == wind.previous_gust_offset, "a paused game's wind stands still");
    wind.clock = WIND_CLOCK_PERIOD - 0.25f;
    advance_scene_winds(registry, 0.5f);
    check(std::abs(wind.clock - 0.25f) < 1e-4f && std::abs(wind.previous_clock + 0.25f) < 1e-4f,
          "the clock wraps, and the frame before stays one step behind it");
    wind.gust_offset = math::vec2(0.0f, WIND_GUST_PERIOD - 0.01f);
    advance_scene_winds(registry, 1.0f);
    check(wind.gust_offset.y >= 0.0f && wind.gust_offset.y < 1.0f &&
              std::abs((wind.gust_offset.y - wind.previous_gust_offset.y) - 5.0f / 20.0f) < 1e-4f,
          "the gusts' travel wraps, and the frame before stays one step behind it");

    // Values out of their ranges are kept in them.
    wind.speed = 1000.0f;
    wind.gust_size = std::numeric_limits<float>::quiet_NaN();
    wind.gust_strength = -3.0f;
    const auto wild = find_scene_wind(registry);
    check(wild.speed == 40.0f && wild.gust_size == 25.0f && wild.gust_strength == 0.0f, "a wild speed, gust size and gust strength are held in their ranges");
    wind.speed = 0.0f;
    check(!get_foliage_wind_field(registry, eye, 15.0f).is_blowing, "a Wind at no speed does not blow");
    check(find_scene_wind(registry).has_wind, "a Wind at no speed is still the scene's Wind");

    // The clouds drift the way the scene's Wind blows, at their Skylight's speed; without a Wind, by its Cloud Wind.
    skylight_component sky;
    sky.set_cloud_speed(36.0f);
    sky.set_cloud_wind_direction(0.0f);
    const math::vec2 north(0.0f, 1.0f);
    sky.update(delta_t(0.1f), north);
    const math::vec2 drifted = sky.get_cloud_wind_offset();
    check(std::abs(drifted.x) < 1e-5f && std::abs(drifted.y) > 0.0f, "the clouds drift the way the scene's Wind blows");
    skylight_component own;
    own.set_cloud_speed(36.0f);
    own.set_cloud_wind_direction(0.0f);
    own.update(delta_t(0.1f));
    check(std::abs(own.get_cloud_wind_offset().y) < 1e-5f && std::abs(own.get_cloud_wind_offset().x) > 0.0f,
          "without a Wind they drift by their Cloud Wind's direction");
    skylight_component east_wind;
    east_wind.set_cloud_speed(36.0f);
    east_wind.set_cloud_wind_direction(90.0f);
    const math::vec2 east(1.0f, 0.0f);
    east_wind.update(delta_t(0.1f), east);
    check(math::length(east_wind.get_cloud_wind_offset() - own.get_cloud_wind_offset()) < 1e-5f,
          "a Wind blowing toward 0 degrees moves the clouds as a Cloud Wind toward 0 degrees does");
    // With scenes loaded beside the main one, the main scene's Wind blows.
    entt::registry beside;
    const auto other = beside.create();
    beside.emplace<root_component>(other).group = MAIN_SCENE_GROUP + 1;
    beside.emplace<wind_component>(other).direction = 0.0f;
    beside.emplace<active_component>(other);
    const auto main_wind = beside.create();
    beside.emplace<wind_component>(main_wind).direction = 90.0f;
    beside.emplace<active_component>(main_wind);
    check(std::abs(find_scene_wind(beside).direction.y - 1.0f) < 1e-5f,
          "the main scene's Wind blows over the scenes loaded beside it");

    // A type's answer and its mesh.
    foliage_type type;
    check(get_foliage_type_wind(type).x == 0.0f && get_foliage_type_wind(type).y == 0.0f, "a new type stands still in the wind");
    type.wind_bend = 3.0f;
    type.wind_flutter = 0.4f;
    type.wind_distance = 0.0f;
    const auto answer = get_foliage_type_wind(type);
    check(answer.x == 2.0f && answer.y == 0.4f && answer.z > 1.0e8f, "a type answers with its bend held to 2, its flutter and no end for a distance of 0");
    const auto shape = get_foliage_type_shape(math::bbox(math::vec3(-1.0f, -3.0f, -1.0f), math::vec3(1.0f, 1.0f, 1.0f)));
    check(shape.x == -3.0f && std::abs(shape.y - 0.25f) < 1e-6f && shape.z == 4.0f, "a mesh's height runs from its lowest point, wherever its origin is");
    foliage_type_draw draw;
    draw.wind = answer;
    check(draw.sways(0.0f), "a bending type sways");
    draw.wind.x = 0.0f;
    check(!draw.sways(0.0f) && draw.sways(0.5f), "a type that only flutters sways in a turbulent wind alone");
    check(!draw.moves(false, 0.5f) && draw.moves(true, 0.5f), "a swaying type moves while the wind blows alone");
    draw.wind = math::vec4(0.0f);
    draw.has_animated_offset = true;
    check(draw.moves(false, 0.0f), "a type whose World Position Offset animates moves in still air too");
    type.wind_stiffness = 2.0f;
    type.wind_branch = -1.0f;
    const math::vec4 reaching(0.0f, 0.0f, 0.3f, 0.5f);
    check(get_foliage_type_sway(type, reaching, nullptr) == math::vec4(0.95f, 0.0f, 0.0f, 0.0f),
          "a type's stiffness is held to 0.95 and its branch sway to 0 or more");
    type.wind_stiffness = 0.4f;
    type.wind_branch = 0.5f;
    foliage_type_draw branching;
    branching.sway = get_foliage_type_sway(type, reaching, nullptr);
    check(branching.sway == math::vec4(0.4f, 0.5f, 0.0f, 0.0f) && branching.sways(0.0f), "a type whose branches sway sways in any wind");
    branching.sway = get_foliage_type_sway(type, math::vec4(0.0f, 0.0f, 0.3f, 0.0f), nullptr);
    check(branching.sway.y == 0.0f && !branching.sways(0.0f), "branches that reach no farther than the trunk do not sway, and cost nothing");

#ifdef GI_TESTS_SHADER_DIR
    const auto wind_shader = read_text(std::string(GI_TESTS_SHADER_DIR) + "/foliage/foliage_wind.sh");
    const std::string swing_define = "#define FOLIAGE_BRANCH_SWING ";
    const auto swing_at = wind_shader.find(swing_define);
    const float shader_swing = swing_at != std::string::npos ? std::stof(wind_shader.substr(swing_at + swing_define.size())) : 0.0f;
    check_near(shader_swing, FOLIAGE_BRANCH_SWING, 1e-6f, "the shader swings branches as far as the cull spheres grow for (FOLIAGE_BRANCH_SWING)");
    check(wind_shader.find("float lean = saturate((share - stiffness) / max(1.0 - stiffness, 0.05));") != std::string::npos &&
              wind_shader.find("sway * lean * lean * (1.0 - stiffness) * reach") != std::string::npos,
          "the part above a plant's stiff share leans as a plant that tall would: at a stiffness of 0, by the share alone");
#endif

    // How the types move in their shadows: a small one moved by its offset, wind or none; a small swaying one while the
    // wind blows; a large one never (trees cast still shadows).
    foliage_view_draw view;
    view.types.resize(3);
    view.input.types.resize(3);
    for(size_t t = 0; t < 3; ++t)
    {
        auto& select = view.input.types[t];
        select.center = math::vec3(0.0f, 0.5f, 0.0f);
        select.radius = t == 2 ? 10.0f : 0.5f;
        select.cull_radius = select.radius;
        select.casts_shadows = true;
    }
    view.types[0].has_animated_shadow = true;
    view.types[1].wind = math::vec4(1.0f, 0.0f, 1.0e9f, 0.0f);
    view.types[2].has_animated_shadow = true;
    foliage_wind_field still_air;
    apply_foliage_wind(view, still_air);
    check(view.types[0].wind.w == FOLIAGE_SHADOW_MOVES && view.types[1].wind.w == FOLIAGE_SHADOW_STILL &&
              view.types[2].wind.w == FOLIAGE_SHADOW_STILL,
          "in still air a small type its material animates moves in its shadows, a swaying one and a large one stand still");
    view.input.types[0].offset_margin = 4.0f;
    apply_foliage_wind(view, still_air);
    check(view.types[0].wind.w == FOLIAGE_SHADOW_STILL, "an offset that carries a small plant far makes it a large one");
    view.input.types[0].offset_margin = 0.0f;
    check(view.input.types[1].sway_margin == 0.0f, "a swaying type's sphere does not grow in still air");
    foliage_wind_field breeze;
    breeze.is_blowing = true;
    breeze.values[0].z = 0.5f;
    apply_foliage_wind(view, breeze);
    check(view.types[0].wind.w == FOLIAGE_SHADOW_MOVES && view.types[1].wind.w == FOLIAGE_SHADOW_SWAYS &&
              view.types[2].wind.w == FOLIAGE_SHADOW_STILL,
          "in the wind the swaying one sways in its shadows too");
    check(view.input.types[1].sway_margin > 0.0f, "and its sphere grows by its swing");
    // Branches sway on top of the lean by their length out from the trunk, at most the span they reach over, along the
    // wind and half as far along the up axis, which a slope can lean into the wind.
    const float leaning = view.input.types[1].sway_margin;
    view.types[1].sway.y = 0.5f;
    view.types[1].branches = math::vec4(0.0f, 0.0f, 0.1f, 1.0f / 0.4f);
    apply_foliage_wind(view, breeze);
    const float wind_strength = breeze.values[0].z * (1.0f + breeze.values[1].x);
    check_near(view.input.types[1].sway_margin - leaning,
               1.5f * FOLIAGE_BRANCH_SWING * 0.5f * wind_strength * 0.4f,
               1e-5f,
               "a type whose branches sway grows its sphere by their farthest swing");
    view.types[1].sway.y = 0.0f;
    view.types[1].branches = math::vec4(0.0f);
    view.input.types[0].casts_shadows = false;
    view.input.types[1].casts_shadows = false;
    apply_foliage_wind(view, breeze);
    check(view.types[0].wind.w == FOLIAGE_SHADOW_STILL && view.types[1].wind.w == FOLIAGE_SHADOW_STILL,
          "a type that casts no shadow moves in none: its plants leave the cached shadows alone");
}

/// How far past a body's side of @p width its wake reaches (get_foliage_interaction_bend).
auto expected_interaction_wake(float width) -> float
{
    return std::min(width * FOLIAGE_INTERACTION_WAKE, FOLIAGE_INTERACTION_MAX_WAKE);
}

void test_interaction()
{
    // A plant bends away from a body that reaches into it, fully where the body's side reaches
    // FOLIAGE_INTERACTION_FULL_DEPTH of its half width into it and less out across the body's wake, by the stamp's
    // weight; not past the wake and its own reach, nor across a height between its foot and its top it does not meet;
    // overlapping bodies bend it the way they push it together, as far as the strongest.
    foliage_interaction interaction;
    interaction.stamps.push_back({math::vec3(0.0f, 0.0f, 0.0f), 1.0f, 1.0f});
    const auto east = get_foliage_interaction_bend(interaction, math::vec3(1.0f, 0.0f, 0.0f), math::vec2(0.5f));
    check(east == math::vec2(1.0f, 0.0f),
          "a plant a body's side reaches the middle of bends fully, away from the body");
    // The wake of a body 1 m wide reaches past its side, and the plant's own 0.5 m beyond that; the push fades out
    // across the wake and the plant's half width short of the full depth.
    const float reach = 1.0f + expected_interaction_wake(1.0f) + 0.5f;
    const float fade = expected_interaction_wake(1.0f) + FOLIAGE_INTERACTION_FULL_DEPTH * 0.5f;
    check_near(get_foliage_interaction_bend(interaction, math::vec3(reach - 0.25f, 0.0f, 0.0f), math::vec2(0.5f)).x,
               0.25f / fade,
               1e-5f,
               "a plant out in the body's wake leans away from it, less the farther out");
    check(get_foliage_interaction_bend(interaction, math::vec3(reach + 0.05f, 0.0f, 0.0f), math::vec2(0.5f)) == math::vec2(0.0f),
          "a plant past the wake and its own reach does not bend");
    check(get_foliage_interaction_bend(interaction, math::vec3(1.0f, 3.0f, 0.0f), math::vec2(0.5f)) == math::vec2(0.0f),
          "a body high above a plant's top does not bend it");
    check(get_foliage_interaction_bend(interaction, math::vec3(0.0f), math::vec2(0.5f)) == math::vec2(0.0f),
          "a plant right under a body has no side to bend to");
    const float full_depth = 1.0f + (1.0f - FOLIAGE_INTERACTION_FULL_DEPTH) * 0.5f;
    check_near(get_foliage_interaction_bend(interaction, math::vec3(full_depth, 0.0f, 0.0f), math::vec2(0.5f)).x,
               1.0f,
               1e-5f,
               "a plant the body's side reaches the full depth into, short of its middle, bends fully");
    const auto edge = get_foliage_interaction_bend(interaction, math::vec3(full_depth + 0.15f, 0.0f, 0.0f), math::vec2(0.5f));
    check_near(edge.x,
               (reach - full_depth - 0.15f) / fade,
               1e-5f,
               "a plant the body's side reaches less far into bends less");
    check(edge.x < 1.0f, "and not fully");
    interaction.stamps.back().weight = 0.5f;
    check_near(get_foliage_interaction_bend(interaction, math::vec3(1.0f, 0.0f, 0.0f), math::vec2(0.5f)).x,
               east.x * 0.5f,
               1e-6f,
               "a fading stamp bends by its weight");
    interaction.stamps = {{math::vec3(0.0f, 0.8f, 0.0f), 0.8f, 1.0f}};
    const auto touched = get_foliage_interaction_bend(interaction, math::vec3(0.7f, 0.8f, 0.0f), math::vec2(0.15f));
    const auto low = get_foliage_interaction_bend(interaction, math::vec3(0.9f, 0.15f, 0.0f), math::vec2(0.15f));
    const auto level = get_foliage_interaction_bend(interaction, math::vec3(0.9f, 0.8f, 0.0f), math::vec2(0.15f));
    check(std::abs(touched.x - 1.0f) < 1e-5f && low.x > 0.0f && low.x < level.x - 0.1f,
          "a ball reaches out its full radius beside its middle, and less into the grass below it");
    interaction.stamps = {{math::vec3(0.0f), 1.0f, 1.0f},
                          {math::vec3(0.0f), 1.0f, 1.0f},
                          {math::vec3(0.0f), 1.0f, 0.5f}};
    check_near(get_foliage_interaction_bend(interaction, math::vec3(1.0f, 0.0f, 0.0f), math::vec2(0.5f)).x,
               east.x,
               1e-6f,
               "stamps that overlap bend a plant no further than the strongest");
    interaction.stamps = {{math::vec3(-0.1f, 0.0f, 0.0f), 5.0f, 1.0f}, {math::vec3(0.0f, 0.0f, -0.1f), 5.0f, 0.8f}};
    const auto between = get_foliage_interaction_bend(interaction, math::vec3(0.0f), math::vec2(0.5f));
    check(between.x > between.y && between.y > 0.0f, "two bodies bend a plant the way they push it together");
    check_near(math::length(between),
               math::length(math::vec2(1.0f, 0.8f)) / 1.8f,
               1e-5f,
               "as far as the strongest pushes it, less where their pushes part");
    interaction.stamps = {{math::vec3(-1.0f, 0.0f, 0.0f), 2.0f, 1.0f}, {math::vec3(1.0f, 0.0f, 0.0f), 2.0f, 1.0f}};
    check(math::length(get_foliage_interaction_bend(interaction, math::vec3(0.0f), math::vec2(0.5f))) < 1e-6f,
          "a plant pushed alike from both sides stands");
    interaction.stamps = {{math::vec3(0.0f), 3.0f, 1.0f}};
    const float large_reach = 3.0f + FOLIAGE_INTERACTION_MAX_WAKE + 0.2f;
    check(get_foliage_interaction_bend(interaction, math::vec3(large_reach - 0.1f, 0.0f, 0.0f), math::vec2(0.2f)).x > 0.0f &&
              get_foliage_interaction_bend(interaction, math::vec3(large_reach + 0.05f, 0.0f, 0.0f), math::vec2(0.2f)) ==
                  math::vec2(0.0f),
          "a large body's wake reaches no farther past its side than the most a wake reaches");
    interaction.stamps = {{math::vec3(0.0f), 0.3f, 1.0f, 1.0f}};
    check(get_foliage_interaction_bend(interaction, math::vec3(0.4f, 0.9f, 0.0f), math::vec2(0.2f)).x > 0.0f,
          "a character's capsule bends the plants along its height");
    check(get_foliage_interaction_bend(interaction, math::vec3(0.4f, 1.6f, 0.0f), math::vec2(0.2f)) == math::vec2(0.0f) &&
              get_foliage_interaction_bend(interaction, math::vec3(0.4f, -0.6f, 0.0f), math::vec2(0.2f)) == math::vec2(0.0f),
          "and none past its ends");
    // A clump of grass wider than it is tall, 1 m across and 0.5 m high: its sphere would reach 0.5 m over its top and
    // 0.25 m past its side, so a box held over it or beside it would lay it over without touching it.
    const math::vec3 clump(1.0f, 0.25f, 0.0f);
    const math::vec2 clump_half(0.5f, 0.25f);
    const float sphere = math::length(math::vec3(clump_half.x, clump_half.y, clump_half.x));
    interaction.stamps = {{math::vec3(0.0f, 0.55f, 0.0f), 0.5f, 1.0f, 1.0f, math::vec2(0.0f), true}};
    check(get_foliage_interaction_bend(interaction, clump, clump_half) == math::vec2(0.0f) &&
              get_foliage_interaction_bend(interaction, clump, math::vec2(sphere)).x > 0.0f,
          "a box held just over a clump's top does not lay it over, though its sphere reaches the box");
    interaction.stamps.back().position.y = 0.45f;
    check(get_foliage_interaction_bend(interaction, clump, clump_half).x > 0.0f,
          "a box low enough to reach into the clump's top lays it over");
    const float side_reach = 0.5f + expected_interaction_wake(0.5f) + clump_half.x;
    check(get_foliage_interaction_bend(interaction, math::vec3(side_reach + 0.05f, 0.25f, 0.0f), clump_half) ==
                  math::vec2(0.0f) &&
              get_foliage_interaction_bend(interaction, math::vec3(side_reach - 0.05f, 0.25f, 0.0f), clump_half).x >
                  0.0f,
          "beside a body, a plant is reached across its half width, not its sphere");

    // The bend a record carries: two whole steps in one float, exactly, 0 for none.
    check(pack_foliage_interaction_bend(math::vec2(0.0f)) == 0.0f &&
              unpack_foliage_interaction_bend(0.0f) == math::vec2(0.0f),
          "a record without a bend reads none");
    bool round_trips = true;
    for(const auto& bend :
        {math::vec2(1.0f, -1.0f), math::vec2(-1.0f, 1.0f), math::vec2(0.25f, -0.5f), math::vec2(-0.001f, 0.75f)})
    {
        const auto back = unpack_foliage_interaction_bend(pack_foliage_interaction_bend(bend));
        round_trips = round_trips && std::abs(back.x - bend.x) <= 0.5f / FOLIAGE_INTERACTION_PACK_STEPS &&
                      std::abs(back.y - bend.y) <= 0.5f / FOLIAGE_INTERACTION_PACK_STEPS;
    }
    check(round_trips, "a bend comes back from its record to within half a step");

    // A run bends the plants all along it, from its nearest place.
    interaction.stamps = {{math::vec3(0.0f), 0.5f, 1.0f, 0.0f, math::vec2(4.0f, 0.0f)}};
    const auto along_run = get_foliage_interaction_bend(interaction, math::vec3(2.0f, 0.0f, 0.4f), math::vec2(0.2f));
    check(std::abs(along_run.x) < 1e-6f && along_run.y > 0.0f, "a plant beside a run bends away from it, across it");
    check(get_foliage_interaction_bend(interaction,
                                       math::vec3(4.05f + 0.5f + expected_interaction_wake(0.5f) + 0.2f, 0.0f, 0.0f),
                                       math::vec2(0.2f)) == math::vec2(0.0f),
          "and none past its end and its wake");
    check(get_foliage_interaction_bend(interaction, math::vec3(2.0f, 0.0f, 0.4f), math::vec2(0.2f), 0u) == math::vec2(0.0f),
          "a stamp the plant's cell leaves out bends nothing");

    // The bodies stamp where they are; a resting one keeps its stamps and their key; each point of a trail stamps the
    // run to the next, fading out over the recovery once the body moves off, slowly at first; a body that goes leaves
    // where it was last seen, and one that comes back elsewhere starts a new trail.
    foliage_interactors interactors;
    const std::vector<math::vec3> no_eyes;
    const std::vector<foliage_interaction_body> bodies = {{math::vec3(0.0f), 0.0f, 0.5f, 7}};
    interactors.update(bodies, no_eyes, 10.0, 1.0f);
    check(interactors.get_interaction().stamps.size() == 1 && interactors.get_interaction().is_active(),
          "a body stamps where it is; the point its trail starts from lies under it and stamps nothing of its own");
    const auto resting_key = interactors.get_interaction().key;
    interactors.update(bodies, no_eyes, 10.3, 1.0f);
    interactors.update(bodies, no_eyes, 10.6, 1.0f);
    check(interactors.get_interaction().stamps.size() == 1 && interactors.get_interaction().key == resting_key,
          "a resting body keeps its stamps and their key, the shadows of the plants it bends cached");
    const std::vector<foliage_interaction_body> jittered = {{math::vec3(0.0001f, -0.0001f, 0.0f), 0.0f, 0.5f, 7}};
    interactors.update(jittered, no_eyes, 10.6, 1.0f);
    check(interactors.get_interaction().key == resting_key,
          "a resting body that jitters by less than a millimetre keeps its key");
    const std::vector<foliage_interaction_body> moved = {{math::vec3(5.0f, 0.0f, 0.0f), 0.0f, 0.5f, 7}};
    interactors.update(moved, no_eyes, 11.1, 1.0f);
    const auto& after = interactors.get_interaction();
    const auto has_stamp = [&](const math::vec3& position, float weight, const math::vec2& run)
    {
        return std::any_of(interactors.get_interaction().stamps.begin(),
                           interactors.get_interaction().stamps.end(),
                           [&](const foliage_interaction_stamp& stamp)
                           {
                               return stamp.position == position && std::abs(stamp.weight - weight) < 1e-5f &&
                                      stamp.run == run;
                           });
    };
    check(after.stamps.size() == 2 && has_stamp(math::vec3(0.0f), 0.75f, math::vec2(5.0f, 0.0f)) &&
              after.box.contains_point(math::vec3(2.5f, 0.0f, 0.0f), 0.0f),
          "where a body rested until half the recovery ago, the run to where it went still bends at three quarters");
    check(get_foliage_interaction_bend(after, math::vec3(2.5f, 0.0f, 0.4f), math::vec2(0.2f)).y > 0.0f,
          "a plant halfway along the way the body went stays bent");
    interactors.update(moved, no_eyes, 11.7, 1.0f);
    check(std::none_of(interactors.get_interaction().stamps.begin(),
                       interactors.get_interaction().stamps.end(),
                       [](const foliage_interaction_stamp& stamp)
                       {
                           return stamp.position == math::vec3(0.0f);
                       }),
          "a trail point older than the recovery bends nothing");
    interactors.update(std::vector<foliage_interaction_body>{}, no_eyes, 11.8, 1.0f);
    check(has_stamp(math::vec3(5.0f, 0.0f, 0.0f), 0.99f, math::vec2(0.0f)),
          "a body that goes leaves a stamp where it was last seen");
    const std::vector<foliage_interaction_body> back = {{math::vec3(50.0f, 0.0f, 0.0f), 0.0f, 0.5f, 7}};
    interactors.update(back, no_eyes, 11.9, 1.0f);
    check(std::all_of(interactors.get_interaction().stamps.begin(),
                      interactors.get_interaction().stamps.end(),
                      [](const foliage_interaction_stamp& stamp)
                      {
                          return math::length(stamp.run) < 1.0f;
                      }),
          "a body that comes back elsewhere starts a new trail, with no run across");
    // A log 4 m long rolling sideways keeps the whole way its footprint went bent, not only one end's.
    foliage_interactors logs;
    logs.update(std::vector<foliage_interaction_body>{{math::vec3(0.0f), 0.4f, 0.2f, 77, math::vec2(4.0f, 0.0f)}},
                no_eyes,
                0.0,
                1.0f);
    logs.update(
        std::vector<foliage_interaction_body>{{math::vec3(0.0f, 0.0f, 1.0f), 0.4f, 0.2f, 77, math::vec2(4.0f, 0.0f)}},
        no_eyes,
        0.3,
        1.0f);
    check(math::length(get_foliage_interaction_bend(logs.get_interaction(), math::vec3(3.0f, 0.2f, 0.5f), math::vec2(0.1f))) > 0.5f,
          "a long body rolling sideways keeps the whole way its footprint went bent");
    // A truck turning on the spot stays where it is: it lays no trail and keeps its key.
    foliage_interactors trucks;
    foliage_interaction_body truck{math::vec3(-2.0f, 0.0f, 0.0f), 1.5f, 1.0f, 99, math::vec2(4.0f, 0.0f), true};
    trucks.update(std::vector<foliage_interaction_body>{truck}, no_eyes, 0.0, 1.0f);
    truck.base = math::vec3(0.0f, 0.0f, -2.0f);
    truck.run = math::vec2(0.0f, 4.0f);
    trucks.update(std::vector<foliage_interaction_body>{truck}, no_eyes, 0.3, 1.0f);
    trucks.update(std::vector<foliage_interaction_body>{truck}, no_eyes, 0.6, 1.0f);
    check(trucks.get_interaction().stamps.size() == 1, "a long body turning on the spot lays no trail");
    // A body running down a slope bends the plants all along each run, down to its lower end.
    foliage_interactors downhill;
    for(int step = 0; step < 3; ++step)
    {
        const float along = 1.9f * float(step);
        downhill.update(
            std::vector<foliage_interaction_body>{{math::vec3(along, -along * 0.58f, 0.0f), 0.0f, 0.4f, 88}},
            no_eyes,
            0.3 * step,
            1.0f);
    }
    check(math::length(
              get_foliage_interaction_bend(downhill.get_interaction(), math::vec3(1.5f, -0.72f, 0.3f), math::vec2(0.15f))) > 0.2f,
          "a trail down a slope keeps the plants bent down to each run's lower end");
    // A box's flat side bends what it reaches across and nothing below its bottom.
    foliage_interaction platform;
    foliage_interaction_stamp deck{math::vec3(0.0f, 2.5f, 0.0f), 3.0f, 1.0f, 0.5f};
    deck.is_flat = true;
    platform.stamps = {deck};
    check(get_foliage_interaction_bend(platform, math::vec3(1.0f, 0.15f, 0.0f), math::vec2(0.15f)) == math::vec2(0.0f) &&
              get_foliage_interaction_bend(platform, math::vec3(3.0f, 2.7f, 0.0f), math::vec2(0.2f)).x > 0.0f,
          "a flat-sided body bends nothing below its bottom and the plants beside it");
    std::vector<math::vec4> flat_uniforms(FOLIAGE_INTERACTION_STAMPS * 2);
    check(write_foliage_interaction_stamps(platform, flat_uniforms.data()) == 1 && flat_uniforms[1].y == -0.5f,
          "the kernel reads a flat-sided stamp's height negative");
    // Farther than the jump and the jump speed for the frame's 0.1 s.
    const float leap = FOLIAGE_INTERACTION_JUMP + FOLIAGE_INTERACTION_JUMP_SPEED * 0.1f + 5.0f;
    const std::vector<foliage_interaction_body> jumped = {{math::vec3(50.0f + leap, 0.0f, 0.0f), 0.0f, 0.5f, 7}};
    interactors.update(jumped, no_eyes, 12.0, 1.0f);
    interactors.update(jumped, no_eyes, 12.3, 1.0f);
    check(std::all_of(interactors.get_interaction().stamps.begin(),
                      interactors.get_interaction().stamps.end(),
                      [](const foliage_interaction_stamp& stamp)
                      {
                          return math::length(stamp.run) < 1.0f;
                      }),
          "and so does one that jumps");
    interactors.update(moved, no_eyes, 12.4, -1.0f);
    check(!interactors.get_interaction().is_active(), "a recovery of 0 or less lays no plant over");
    interactors.update(bodies, no_eyes, 20.0, 1.0f);
    interactors.update(bodies, no_eyes, 5.0, 1.0f);
    check(interactors.get_interaction().stamps.size() == 1, "a game time that goes back starts the trails again");
    // More bodies than it takes: the ones nearest a camera; trails past their points grow their runs instead.
    std::vector<foliage_interaction_body> crowd;
    for(uint32_t i = 0; i < FOLIAGE_INTERACTION_CANDIDATES + 10; ++i)
    {
        crowd.push_back({math::vec3(float(i), 0.0f, 0.0f), 0.0f, 0.25f, 100 + i});
    }
    const std::vector<math::vec3> far_east = {math::vec3(5000.0f, 0.0f, 0.0f)};
    interactors.reset();
    interactors.update(crowd, far_east, 30.0, 10.0f);
    const auto& crowded = interactors.get_interaction().stamps;
    const float farthest_taken = float(crowd.size() - FOLIAGE_INTERACTION_BODIES);
    check(crowded.size() == FOLIAGE_INTERACTION_BODIES && std::none_of(crowded.begin(),
                                                                       crowded.end(),
                                                                       [&](const foliage_interaction_stamp& stamp)
                                                                       {
                                                                           return stamp.position.x < farthest_taken;
                                                                       }),
          "with more bodies than it takes, the ones nearest a camera bend plants");
    for(int step = 1; step <= 8; ++step)
    {
        for(auto& body : crowd)
        {
            body.base.z += 1.0f;
        }
        interactors.update(crowd, far_east, 30.0 + 0.3 * step, 10.0f);
    }
    check(interactors.get_interaction().stamps.size() <= FOLIAGE_INTERACTION_CANDIDATES,
          "a crowd that keeps moving lays no more stamps than the most it takes");
    // Trails of more stamps than it takes: the ones nearest a camera, whatever the bodies' ids.
    std::vector<foliage_interaction_body> walkers;
    for(uint32_t i = 0; i < 300; ++i)
    {
        walkers.push_back({math::vec3(float(i) * 3.0f, 0.0f, 0.0f), 0.0f, 0.25f, 5000 + i});
    }
    interactors.reset();
    for(int step = 0; step <= 6; ++step)
    {
        for(auto& body : walkers)
        {
            body.base.z = float(step);
        }
        interactors.update(walkers, far_east, 40.0 + 0.3 * step, 1.0f);
    }
    const auto& walked = interactors.get_interaction().stamps;
    const auto is_trail = [](const foliage_interaction_stamp& stamp)
    {
        return stamp.weight < 1.0f || stamp.run != math::vec2(0.0f);
    };
    check(walked.size() == FOLIAGE_INTERACTION_CANDIDATES &&
              std::any_of(walked.begin(),
                          walked.end(),
                          [&](const foliage_interaction_stamp& stamp)
                          {
                              return is_trail(stamp) && stamp.position.x > 890.0f;
                          }) &&
              std::none_of(walked.begin(),
                           walked.end(),
                           [&](const foliage_interaction_stamp& stamp)
                           {
                               return is_trail(stamp) && stamp.position.x < 100.0f;
                           }),
          "with more trail stamps than it takes, the ones nearest a camera bend plants");
    // Bodies that respawn far away every frame keep the trails to their most points, the oldest leaving first.
    std::vector<foliage_interaction_body> respawned(FOLIAGE_INTERACTION_CANDIDATES,
                                                    foliage_interaction_body{math::vec3(0.0f), 0.0f, 0.25f, 0});
    interactors.reset();
    for(int frame = 0; frame < 60; ++frame)
    {
        for(uint32_t i = 0; i < uint32_t(respawned.size()); ++i)
        {
            respawned[i] = {math::vec3(float(i), 0.0f, float(frame % 2) * 100.0f), 0.0f, 0.25f, 9000 + i};
        }
        interactors.update(respawned, far_east, 60.0 + frame / 60.0, 1.5f);
    }
    check(interactors.get_interaction().stamps.size() <= FOLIAGE_INTERACTION_CANDIDATES &&
              std::all_of(interactors.get_interaction().stamps.begin(),
                          interactors.get_interaction().stamps.end(),
                          [](const foliage_interaction_stamp& stamp)
                          {
                              return math::length(stamp.run) < 1.0f;
                          }),
          "bodies that respawn far away every frame keep the trails bounded and lay no run across");

    // Each draw picks the stamps that reach its plants, the ones nearest its camera first, keyed whatever their order.
    foliage_interaction all;
    for(int i = 0; i < int(FOLIAGE_INTERACTION_STAMPS) + 8; ++i)
    {
        all.stamps.push_back({math::vec3(float(i), 0.0f, 0.0f), 0.5f, 1.0f, 1.5f});
        all.box.add_point(math::vec3(float(i)) - math::vec3(1.0f));
        all.box.add_point(math::vec3(float(i)) + math::vec3(2.0f));
    }
    foliage_interaction picked;
    const float draw_end = 9.7f;
    select_foliage_interaction(all,
                               math::bbox(math::vec3(0.0f, -1.0f, -1.0f), math::vec3(draw_end, 1.0f, 1.0f)),
                               math::vec3(0.0f),
                               picked);
    // A stamp's box reaches across by its radius and its wake.
    const float across = 0.5f + expected_interaction_wake(0.5f);
    check(picked.stamps.size() == size_t(std::floor(draw_end + across)) + 1,
          "a draw takes the stamps that reach into its plants' box");
    const math::bbox everywhere(math::vec3(-100.0f), math::vec3(100.0f));
    const math::vec3 far_eye(float(all.stamps.size()) + 10.0f, 0.0f, 0.0f);
    select_foliage_interaction(all, everywhere, far_eye, picked);
    const auto farthest_kept =
        std::min_element(picked.stamps.begin(),
                         picked.stamps.end(),
                         [](const foliage_interaction_stamp& lhs, const foliage_interaction_stamp& rhs)
                         {
                             return lhs.position.x < rhs.position.x;
                         });
    check(picked.stamps.size() == FOLIAGE_INTERACTION_STAMPS &&
              farthest_kept->position.x == float(all.stamps.size() - FOLIAGE_INTERACTION_STAMPS),
          "with more stamps than the cull reads, the ones nearest the camera bend plants");
    const auto picked_key = picked.key;
    std::reverse(all.stamps.begin(), all.stamps.end());
    select_foliage_interaction(all, everywhere, far_eye, picked);
    check(picked.key == picked_key && picked_key != 0, "a draw's key is what its stamps are, whatever their order");
    // A faded trail counts as farther: a body is not left out for the old trail nearer the camera.
    foliage_interaction faded;
    for(int i = 1; i <= 40; ++i)
    {
        faded.stamps.push_back({math::vec3(float(i), 0.0f, 0.0f), 0.5f, 0.25f});
    }
    faded.stamps.push_back({math::vec3(60.0f, 0.0f, 0.0f), 0.5f, 1.0f});
    for(const auto& stamp : faded.stamps)
    {
        faded.box.add_point(stamp.position - math::vec3(1.0f));
        faded.box.add_point(stamp.position + math::vec3(1.0f));
    }
    select_foliage_interaction(faded, everywhere, math::vec3(0.0f), picked);
    check(std::any_of(picked.stamps.begin(),
                      picked.stamps.end(),
                      [](const foliage_interaction_stamp& stamp)
                      {
                          return stamp.position.x == 60.0f;
                      }),
          "a body farther than faded trails still bends plants");
    select_foliage_interaction(all, math::bbox(math::vec3(500.0f), math::vec3(600.0f)), far_eye, picked);
    check(!picked.is_active() && picked.key == 0, "a draw no stamp reaches takes none");
    std::vector<math::vec4> uniforms(FOLIAGE_INTERACTION_STAMPS * 2);
    foliage_interaction one;
    one.stamps = {{math::vec3(1.0f), 0.5f, 1.0f, 1.5f, math::vec2(2.0f, -1.0f)}};
    check(write_foliage_interaction_stamps(one, uniforms.data()) == 1 &&
              uniforms[0] == math::vec4(1.0f, 1.0f, 1.0f, 0.5f) && uniforms[1] == math::vec4(1.0f, 1.5f, 2.0f, -1.0f),
          "the kernel reads each stamp as its axis's foot and radius, then its weight, its axis's height and its run");
    check(get_foliage_interaction_mask(one, math::bbox(math::vec3(2.5f, 0.0f, -0.5f), math::vec3(3.0f, 2.0f, 0.0f))) ==
                  1u &&
              get_foliage_interaction_mask(one, math::bbox(math::vec3(5.0f), math::vec3(6.0f))) == 0u,
          "a cell takes the stamps whose run reaches into its box");

    // The CPU selection bends the plants a body reaches into their records; a type bodies do not bend keeps none.
    const auto store = make_grid_store(64, 4.0f);
    const auto infos = make_infos(store);
    foliage_select_input input;
    input.store = &store;
    input.cells = &infos;
    input.types = {make_select_type(4)};
    input.types[0].interaction = 1.0f;
    foliage_interactors walker;
    walker.update(std::vector<foliage_interaction_body>{{math::vec3(130.0f, 5.0f, 0.0f), 0.0f, 1.0f, 1}},
                  no_eyes,
                  0.0,
                  1.0f);
    input.interaction = &walker.get_interaction();
    const math::vec3 eye(128.0f, 20.0f, -30.0f);
    const auto frustum = make_perspective_frustum(eye, math::vec3(128.0f, 0.0f, 128.0f), 2000.0f);
    foliage_select_view view;
    view.eye = eye;
    view.focal = 1.0f / std::tan(math::radians(30.0f));
    view.frustum = &frustum;
    foliage_selection selection;
    select_foliage(input, view, selection, false);
    const auto plants = flatten(store);
    math::vec2 near_bend(0.0f);
    bool far_still = true;
    for(const auto& record : selection.records)
    {
        const auto index = get_foliage_record_index(record);
        const auto bend = unpack_foliage_interaction_bend(record.bend);
        // The body's 1 m radius, its wake and the plant's own.
        const bool is_near = math::length(math::vec2(plants[index].position.x - 130.0f, plants[index].position.z)) <
                             1.0f + expected_interaction_wake(1.0f) + input.types[0].radius;
        near_bend = std::abs(plants[index].position.x - 128.0f) < 0.01f && std::abs(plants[index].position.z) < 0.01f
                        ? bend
                        : near_bend;
        far_still = far_still && (is_near || bend == math::vec2(0.0f));
    }
    check(near_bend.x < 0.0f && std::abs(near_bend.y) < 1e-3f, "the plant west of a body bends west, away from it");
    check(far_still, "the plants it does not reach keep no bend");
    input.types[0].interaction = 0.0f;
    foliage_selection unbent;
    select_foliage(input, view, unbent, false);
    check(std::all_of(unbent.records.begin(),
                      unbent.records.end(),
                      [](const foliage_gpu_record& record)
                      {
                          return record.bend == 0.0f;
                      }),
          "a type bodies do not bend keeps no bend");

    // How far bodies lay a type over grows its sphere while they bend plants; a small type moves in its shadows then.
    foliage_type type;
    type.interaction_mode = foliage_interaction_mode::custom;
    type.interaction_amount = 0.7f;
    foliage_view_draw bent;
    bent.types.resize(1);
    bent.input.types.resize(1);
    bent.types[0].sway = get_foliage_type_sway(type, math::vec4(0.0f), nullptr);
    auto& select = bent.input.types[0];
    select.center = math::vec3(0.0f, 0.5f, 0.0f);
    select.radius = 0.5f;
    select.cull_radius = select.radius;
    select.casts_shadows = true;
    foliage_wind_field still_air;
    apply_foliage_wind(bent, still_air);
    check(bent.types[0].sway.z == 0.7f && select.sway_margin == 0.0f && select.interaction == 0.0f &&
              bent.types[0].wind.w == FOLIAGE_SHADOW_STILL,
          "without bodies the cull bends no plant, a plant's sphere does not grow and its shadow stands still");
    bent.is_bending = true;
    apply_foliage_wind(bent, still_air);
    check(bent.types[0].wind.w == FOLIAGE_SHADOW_MOVES && select.interaction == 0.0f && select.sway_margin == 0.0f,
          "while bodies bend plants elsewhere a small type moves in its shadows, its cull bending none of its plants");
    bent.interaction.stamps = {{math::vec3(0.0f), 0.5f, 1.0f}};
    apply_foliage_wind(bent, still_air);
    check(select.interaction == 0.7f,
          "while bodies bend a draw's plants its cull works out the bends of a type they lay over");
    // Every vertex turns about the base as foliage_wind.sh turns it, by at most the top's turn: whichever way it
    // points, against the push or across it, above the base or below it, and laid on its floor once turned below it, it
    // moves no farther than the plant's sphere grows, which is the chord of the top's turn.
    const float bent_reach = select.get_reach();
    const float top_turn = FOLIAGE_INTERACTION_TURN * 0.7f;
    check_near(select.sway_margin,
               2.0f * std::sin(0.5f * top_turn) * bent_reach,
               1e-6f,
               "while bodies bend plants a plant's sphere grows by the chord of the top's turn");
    // Each vertex turns as foliage_body_turn_above turns it: by at most the top's turn about the axis that turns up
    // toward +x, cut short where it would come down to its floor (FOLIAGE_INTERACTION_FLOOR of the plant's height, here
    // its reach, or its own height if lower), and not at all at or below the base.
    const math::vec3 axis(0.0f, 0.0f, -1.0f);
    const math::vec3 along_push = math::cross(axis, math::vec3(0.0f, 1.0f, 0.0f));
    float farthest = 0.0f;
    float lowest_above_floor = 1.0f;
    const float floor_lift = FOLIAGE_INTERACTION_FLOOR * bent_reach;
    for(int i = 0; i < 128; ++i)
    {
        // Levers all around, from under the base to near the top, and some between the base and the floor.
        const float azimuth = 6.2831853f * float(i % 16) / 16.0f;
        const int row = i / 16;
        const float elevation = row < 6 ? -0.6f + 2.1f * float(row) / 5.0f : 0.0f;
        const float lift = row == 6 ? 0.5f * floor_lift : (row == 7 ? 0.0f : bent_reach * std::sin(elevation));
        const float out = row < 6 ? bent_reach * std::cos(elevation) : 0.5f * bent_reach;
        const math::vec3 lever(out * std::cos(azimuth), lift, out * std::sin(azimuth));
        const float floor_height = std::min(lever.y, floor_lift);
        const float along = math::dot(lever, along_push);
        const float size = std::sqrt(lever.y * lever.y + along * along);
        float turn = 0.0f;
        if(lever.y > 0.0f && size > 1e-6f)
        {
            const float angle = top_turn;
            const float to_floor = std::acos(std::clamp(floor_height / size, -1.0f, 1.0f)) - std::atan2(along, lever.y);
            turn = lever.y * std::cos(angle) - along * std::sin(angle) >= floor_height
                       ? angle
                       : std::clamp(to_floor, 0.0f, angle);
        }
        const math::vec3 turned = lever * std::cos(turn) + math::cross(axis, lever) * std::sin(turn) +
                                  axis * (math::dot(axis, lever) * (1.0f - std::cos(turn)));
        farthest = std::max(farthest, math::length(turned - lever));
        lowest_above_floor = std::min(lowest_above_floor, turned.y - floor_height);
    }
    check(farthest > 0.0f && farthest <= select.sway_margin + 1e-5f,
          "and no vertex moves farther: " + std::to_string(farthest) + " of " + std::to_string(select.sway_margin));
    check(lowest_above_floor > -1e-5f, "and none comes down below its floor: " + std::to_string(lowest_above_floor));
    check(bent.types[0].wind.w == FOLIAGE_SHADOW_MOVES, "and a small type moves in its shadows");
    unbend_foliage_still_shadows(bent);
    check(select.interaction == 0.7f, "a type that moves in its shadows bends in them");
    select.casts_shadows = false;
    apply_foliage_wind(bent, still_air);
    unbend_foliage_still_shadows(bent);
    check(bent.types[0].wind.w == FOLIAGE_SHADOW_STILL && select.interaction == 0.0f,
          "a type whose shadows stand still casts them unbent, as the cached ones are");
    // A draw's shadows take the stamps near the camera alone, and none while no plant moves in its shadows.
    const auto shadow_store = make_grid_store(16, 4.0f);
    const auto shadow_infos = make_infos(shadow_store);
    foliage_view_draw shadows;
    shadows.input.store = &shadow_store;
    shadows.input.cells = &shadow_infos;
    shadows.input.types = {make_select_type(4)};
    foliage_interaction near_and_far;
    near_and_far.stamps = {{math::vec3(4.0f, 0.0f, 4.0f), 0.5f, 1.0f}, {math::vec3(56.0f, 0.0f, 56.0f), 0.5f, 1.0f}};
    for(const auto& stamp : near_and_far.stamps)
    {
        near_and_far.box.add_point(stamp.position - math::vec3(1.0f));
        near_and_far.box.add_point(stamp.position + math::vec3(1.0f));
    }
    near_and_far.is_bending = true;
    apply_foliage_shadow_interaction(shadows, &near_and_far, math::vec3(0.0f), 15.0f);
    check(shadows.interaction.stamps.size() == 1 && shadows.input.interaction == &shadows.interaction &&
              shadows.is_bending,
          "a draw's shadows take the stamps within the shadow wind distance of the camera");
    // With more stamps than the cull reads, the shadows take the view's own, those near the camera.
    foliage_interaction crowded_field;
    crowded_field.is_bending = true;
    for(int i = 0; i < 20; ++i)
    {
        crowded_field.stamps.push_back({math::vec3(2.0f + float(i) * 0.5f, 0.0f, 2.0f), 0.5f, 0.3f});
        crowded_field.stamps.push_back({math::vec3(30.0f + float(i), 0.0f, 30.0f), 0.5f, 1.0f});
    }
    for(const auto& stamp : crowded_field.stamps)
    {
        crowded_field.box.add_point(stamp.position - math::vec3(1.0f));
        crowded_field.box.add_point(stamp.position + math::vec3(1.0f));
    }
    foliage_view_draw view_draw;
    view_draw.input = shadows.input;
    apply_foliage_interaction(view_draw, &crowded_field, math::vec3(0.0f));
    apply_foliage_shadow_interaction(shadows, &crowded_field, math::vec3(0.0f), 15.0f);
    const bool is_subset = std::all_of(shadows.interaction.stamps.begin(),
                                       shadows.interaction.stamps.end(),
                                       [&](const foliage_interaction_stamp& stamp)
                                       {
                                           return std::any_of(view_draw.interaction.stamps.begin(),
                                                              view_draw.interaction.stamps.end(),
                                                              [&](const foliage_interaction_stamp& kept)
                                                              {
                                                                  return kept.position == stamp.position;
                                                              });
                                       });
    check(view_draw.interaction.stamps.size() == FOLIAGE_INTERACTION_STAMPS && !shadows.interaction.stamps.empty() &&
              is_subset,
          "a plant's shadow bends by the stamps the plant does");
    apply_foliage_shadow_interaction(shadows, &near_and_far, math::vec3(0.0f), 0.0f);
    check(!shadows.interaction.is_active() && shadows.input.interaction == nullptr && !shadows.is_bending,
          "and none at a distance of 0, where no plant moves in its shadows");
    apply_foliage_interaction(shadows, &near_and_far, math::vec3(0.0f));
    check(shadows.interaction.stamps.size() == 2, "the camera's draw takes every stamp that reaches its plants");
    apply_foliage_interaction(shadows, nullptr, math::vec3(0.0f));
    check(!shadows.interaction.is_active() && shadows.input.interaction == nullptr && !shadows.is_bending,
          "and none in a scene no body reaches");
#ifdef GI_TESTS_SHADER_DIR
    const auto wind_shader = read_text(std::string(GI_TESTS_SHADER_DIR) + "/foliage/foliage_wind.sh");
    const std::string bend_define = "#define FOLIAGE_INTERACTION_TURN ";
    const auto bend_at = wind_shader.find(bend_define);
    const float shader_bend =
        bend_at != std::string::npos ? std::stof(wind_shader.substr(bend_at + bend_define.size())) : 0.0f;
    check_near(shader_bend,
               FOLIAGE_INTERACTION_TURN,
               1e-6f,
               "the shader lays plants over as far as the cull spheres grow for");
    const std::string floor_define = "#define FOLIAGE_INTERACTION_FLOOR ";
    const auto floor_at = wind_shader.find(floor_define);
    const float shader_floor =
        floor_at != std::string::npos ? std::stof(wind_shader.substr(floor_at + floor_define.size())) : -1.0f;
    check_near(shader_floor, FOLIAGE_INTERACTION_FLOOR, 1e-6f, "and rests what it lays flat where the suite does");
#endif
}

/// The bodies that bend plants: a body of one sphere as that ball, any other as the flat-sided capsule along its
/// shapes' footprint, a character as its upright capsule, a kinematic body as a dynamic one; a sensor, a static body
/// and an inactive one bend none.
void test_interaction_bodies(rtti::context& ctx)
{
    auto& registry = *ctx.get_cached<ecs>().get_scene().registry;
    const math::vec3 origin(-3000.0f, 0.0f, -3000.0f);
    const auto make_ball = [&](const char* name, rigidbody_type type, bool sensor, bool active)
    {
        auto ball = scene::create_entity(registry, name);
        ball.get<transform_component>().set_position_global(origin);
        ball.get<transform_component>().set_active(active);
        auto& body = ball.emplace<physics_component>();
        body.set_body_type(type);
        body.set_is_sensor(sensor);
        physics_compound_shape compound;
        physics_sphere_shape sphere;
        sphere.radius = 0.5f;
        compound.shape = sphere;
        body.set_shapes({compound});
        return ball;
    };
    std::vector<entt::handle> entities = {make_ball("ball", rigidbody_type::dynamic, false, true),
                                          make_ball("sensor", rigidbody_type::dynamic, true, true),
                                          make_ball("static", rigidbody_type::static_body, false, true),
                                          make_ball("inactive", rigidbody_type::dynamic, false, false)};
    // A kinematic ball, as a script moves one, 40 m along.
    entities.push_back(make_ball("kinematic", rigidbody_type::kinematic, false, true));
    entities.back().get<transform_component>().set_position_global(origin + math::vec3(40.0f, 0.0f, 0.0f));
    auto walker = scene::create_entity(registry, "walker");
    walker.get<transform_component>().set_position_global(origin + math::vec3(4.0f, 0.0f, 0.0f));
    auto& character = walker.emplace<character_controller_component>();
    character.set_radius(0.4f);
    character.set_height(1.8f);
    character.set_center(math::vec3(0.0f, 0.9f, 0.0f));
    entities.push_back(walker);
    // A 1 m crate whose box sits half a metre above its origin, and a body of two balls 2 m apart.
    const auto make_body =
        [&](const char* name, const math::vec3& offset, const std::vector<physics_compound_shape>& shapes)
    {
        auto entity = scene::create_entity(registry, name);
        entity.get<transform_component>().set_position_global(origin + offset);
        auto& body = entity.emplace<physics_component>();
        body.set_body_type(rigidbody_type::dynamic);
        body.set_shapes(shapes);
        entities.push_back(entity);
    };
    physics_box_shape box;
    box.center = math::vec3(0.0f, 0.5f, 0.0f);
    box.extends = math::vec3(1.0f);
    physics_compound_shape crate;
    crate.shape = box;
    make_body("crate", math::vec3(8.0f, 0.0f, 0.0f), {crate});
    // A car 4.5 m long, turned to run along x.
    physics_box_shape chassis;
    chassis.extends = math::vec3(2.0f, 1.4f, 4.5f);
    physics_compound_shape car;
    car.shape = chassis;
    make_body("car", math::vec3(20.0f, 1.0f, 0.0f), {car});
    entities.back().get<transform_component>().set_rotation_euler_global(math::vec3(0.0f, 90.0f, 0.0f));
    // A 1 m box turned a quarter in a body stretched 4 times along x: as the physics places it, 4 m along x.
    physics_box_shape turned;
    turned.rotation = math::vec3(0.0f, 90.0f, 0.0f);
    physics_compound_shape plank;
    plank.shape = turned;
    make_body("plank", math::vec3(30.0f, 1.0f, 0.0f), {plank});
    entities.back().get<transform_component>().set_scale_global(math::vec3(4.0f, 1.0f, 1.0f));
    physics_sphere_shape left;
    left.center = math::vec3(-1.0f, 0.0f, 0.0f);
    left.radius = 0.5f;
    physics_sphere_shape right = left;
    right.center.x = 1.0f;
    physics_compound_shape left_ball;
    left_ball.shape = left;
    physics_compound_shape right_ball;
    right_ball.shape = right;
    make_body("pair", math::vec3(12.0f, 0.0f, 0.0f), {left_ball, right_ball});
    std::vector<foliage_interaction_body> bodies;
    gather_foliage_interaction_bodies(registry, bodies);
    const auto near_x = [&](float x)
    {
        return std::find_if(bodies.begin(),
                            bodies.end(),
                            [&](const foliage_interaction_body& body)
                            {
                                return std::abs(body.base.x + body.run.x * 0.5f - (origin.x + x)) < 1e-3f;
                            });
    };
    const auto crate_at = near_x(8.0f);
    const auto car_at = near_x(20.0f);
    const auto plank_at = near_x(30.0f);
    const auto pair_at = near_x(12.0f);
    check(crate_at != bodies.end() && std::abs(crate_at->base.y) < 1e-5f && std::abs(crate_at->height - 1.0f) < 1e-5f &&
              std::abs(crate_at->radius - 0.5f) < 1e-5f && crate_at->run == math::vec2(0.0f) && crate_at->is_flat,
          "a crate bends plants as the capsule its box stands in, from its bottom to its top");
    check(car_at != bodies.end() && std::abs(car_at->radius - 1.0f) < 1e-4f &&
              std::abs(math::length(car_at->run) - 2.5f) < 1e-4f && std::abs(car_at->run.y) < 1e-4f,
          "a car bends them as wide as it is, along its length");
    check(plank_at != bodies.end() && std::abs(math::length(plank_at->run) - 3.0f) < 1e-4f &&
              std::abs(plank_at->run.y) < 1e-4f && std::abs(plank_at->radius - 0.5f) < 1e-4f,
          "a box turned in a stretched body bends them where the physics puts it");
    check(pair_at != bodies.end() && std::abs(pair_at->radius - 0.5f) < 1e-5f &&
              std::abs(math::length(pair_at->run) - 2.0f) < 1e-5f,
          "a body of several shapes as the capsule along the footprint of the box that holds them");
    const auto ball_at = std::find_if(bodies.begin(),
                                      bodies.end(),
                                      [&](const foliage_interaction_body& body)
                                      {
                                          return body.base == origin;
                                      });
    const auto walker_at = std::find_if(bodies.begin(),
                                        bodies.end(),
                                        [&](const foliage_interaction_body& body)
                                        {
                                            return body.base.x == origin.x + 4.0f;
                                        });
    // The bodies this case made, whatever else the scene holds.
    const auto made = std::count_if(bodies.begin(),
                                    bodies.end(),
                                    [&](const foliage_interaction_body& body)
                                    {
                                        return math::distance(body.base, origin) < 100.0f;
                                    });
    check(made == 7, "a sensor, a static body and an inactive one bend no plant (" + std::to_string(made) + " bend)");
    check(ball_at != bodies.end() && ball_at->height == 0.0f && ball_at->radius == 0.5f,
          "a dynamic body bends plants as a ball");
    check(walker_at != bodies.end() && walker_at->base == origin + math::vec3(4.0f, 0.4f, 0.0f) &&
              std::abs(walker_at->height - 1.0f) < 1e-5f && walker_at->radius == 0.4f,
          "a character bends them as its capsule, from the foot of its axis up");
    for(auto& entity : entities)
    {
        scene::destroy_entity(entity);
    }
}

void test_base_shade()
{
    foliage_type type;
    check(get_foliage_type_base_light(type) == 0.0f, "a new type lets all the light reach its plants' base");
    type.base_shade = 0.75f;
    const float light = get_foliage_type_base_light(type);
    check_near(light, -2.0f, 1e-6f, "a Base Shade of three quarters lets a quarter of the light reach the base");
#ifdef GI_TESTS_SHADER_DIR
    // The shaders read the value as a log2: the foliage vertex variant passes exp2(value * (1 - the vertex's height
    // share)) on (1 - Base Shade at the lowest point, all the light at the top), and the G-buffer darkens by it.
    const std::string shaders = GI_TESTS_SHADER_DIR;
    const auto instance = read_text(shaders + "/foliage/foliage_instance.sh");
    const auto vertex = read_text(shaders + "/deferred_geom/vs_deferred_geom.sh");
    const auto pixel = read_text(shaders + "/material_graph/fs_material_graph_gbuffer.sh");
    check(instance.find("exp2(u_foliage_params.w * (1.0 - saturate(foliage_height_share(_vertex))))") != std::string::npos &&
              vertex.find("foliage_base_light(a_position),") != std::string::npos &&
              pixel.find("gbuffer.base_color *= v_lod_params.z;") != std::string::npos,
          "the foliage vertex shader turns the value into the light at each vertex, which darkens the plant's colour");
#endif
    type.base_shade = 2.0f;
    check_near(get_foliage_type_base_light(type), std::log2(1.0f - FOLIAGE_MAX_BASE_SHADE), 1e-6f, "a Base Shade past the most is held to it");
    type.base_shade = -1.0f;
    check(get_foliage_type_base_light(type) == 0.0f, "a negative Base Shade shades nothing");
    type.base_shade = std::numeric_limits<float>::quiet_NaN();
    check(get_foliage_type_base_light(type) == 0.0f, "a Base Shade that is not a number shades nothing");
    type.base_shade = 0.75f;
    type.use_impostor = true;
    check(get_foliage_type_base_light(type) == 0.0f, "a type that draws an impostor is not shaded: its impostor is baked unshaded");
}

/// The impostor's far form (foliage_lod_table::far_impostor_lod) is a variant of the impostor's pixel shader that reads
/// the frame that weighs most and still writes its surface's depth.
void test_far_impostor_shaders()
{
#ifdef GI_TESTS_SHADER_DIR
    const std::string shaders = GI_TESTS_SHADER_DIR;
    const auto pixel = read_text(shaders + "/foliage/fs_foliage_impostor.eshader");
    std::smatch far_block;
    const bool has_far_block =
        std::regex_search(pixel, far_block, std::regex(R"(#if IMPOSTOR_FAR\s+vec2 frame = weights\.x >= max\(weights\.y, weights\.z\))"));
    const auto far_start = has_far_block ? size_t(far_block.position(0)) : std::string::npos;
    check(std::regex_search(pixel, std::regex(R"(\n\s*far\s+IMPOSTOR_FAR\s*\n)")) && has_far_block &&
              pixel.find("float depth = saturate(clip.z / clip.w);", far_start) != std::string::npos &&
              pixel.find("gl_FragDepth = depth;", far_start) != std::string::npos,
          "the impostor's pixel shader has the far form's variant, which reads the frame that weighs most and writes depth");
#else
    check(false, "the far form's shader is checked against the engine's shader sources (GI_TESTS_SHADER_DIR)");
#endif
}

/// foliage_canopy.sh's foliage_canopy_light with u_foliage_canopy set to @p canopy.
auto get_canopy_light(const std::array<math::vec4, 2>& canopy, const math::vec3& point) -> float
{
    const float depth = 1.0f - std::clamp(math::length((point - math::vec3(canopy[0])) * math::vec3(canopy[1])), 0.0f, 1.0f);
    return std::exp2(canopy[0].w * depth);
}

void test_gi_canopy()
{
    // A canopy of 100 square metres of leaf cards in a 4 x 4 x 2 m box: half of it leaves, spread through the inscribed
    // ellipsoid, losing half the light per unit of leaf area along a ray.
    const math::bbox canopy(math::vec3(-2.0f, 3.0f, -1.0f), math::vec3(2.0f, 7.0f, 1.0f));
    const auto shape = get_foliage_gi_canopy_shape(canopy, 100.0f, 8.0f);
    const float volume = 4.0f / 3.0f * math::pi<float>() * 2.0f * 2.0f * 1.0f;
    check(std::abs(shape.extinction - 0.5f * 0.5f * 100.0f / volume) < 1e-4f && shape.centre == math::vec3(0.0f, 5.0f, 0.0f) &&
              shape.radii == math::vec3(2.0f, 2.0f, 1.0f),
          "a canopy's extinction is the leaf projection times its leaves' area over the inscribed ellipsoid's volume");
    check(get_foliage_gi_canopy_shape(canopy, 100.0f, 1.5f).extinction == 0.0f &&
              get_foliage_gi_canopy_shape(canopy, 0.0f, 8.0f).extinction == 0.0f &&
              get_foliage_gi_canopy_shape(math::bbox{}, 100.0f, 8.0f).extinction == 0.0f,
          "a plant under the GI height, without leaf cards or without a canopy stays out of GI");

    // The box is centred on the eye and moves in whole steps: it holds still while the eye moves within one.
    const math::vec3 box_min = get_foliage_gi_canopy_box_min(math::vec3(10.0f, 5.0f, -3.0f), 1.0f, 0.0f);
    check(box_min == math::vec3(-120.0f, -64.0f, -136.0f) && get_foliage_gi_canopy_box_min(math::vec3(12.0f, 6.0f, -1.0f), 1.0f, 0.0f) == box_min &&
              get_foliage_gi_canopy_box_min(math::vec3(18.0f, 5.0f, -3.0f), 1.0f, 0.0f) != box_min,
          "the canopy box is centred on the eye in whole steps of FOLIAGE_GI_CANOPY_SNAP");
    // In height it holds every canopy when they fit: a camera high above a forest keeps the forest's canopy.
    check(get_foliage_gi_canopy_box_min(math::vec3(10.0f, 400.0f, -3.0f), 100.0f, 180.0f).y == 96.0f &&
              get_foliage_gi_canopy_box_min(math::vec3(10.0f, -50.0f, -3.0f), 100.0f, 180.0f).y == 96.0f,
          "the canopy box holds every canopy that fits in its height, wherever the eye is");
    // Canopies taller than the box: centred on the eye within them, its top over the highest or its bottom under the lowest.
    check(get_foliage_gi_canopy_box_min(math::vec3(0.0f, 300.0f, 0.0f), 0.0f, 500.0f).y == 232.0f &&
              get_foliage_gi_canopy_box_min(math::vec3(0.0f, -50.0f, 0.0f), 0.0f, 500.0f).y == 0.0f &&
              get_foliage_gi_canopy_box_min(math::vec3(0.0f, 1000.0f, 0.0f), 0.0f, 500.0f).y == 376.0f,
          "a canopy box shorter than its canopies follows the eye within them, in whole steps");
    // A box the volume has stays while the eye wanders within half a step past the band that chose it, so an eye that
    // sways across a step's edge does not rebuild the volume every frame.
    const auto held = hpp::optional<math::vec3>(box_min);
    check(get_foliage_gi_canopy_box_min(math::vec3(18.0f, 5.0f, -3.0f), 1.0f, 0.0f, held) == box_min &&
              get_foliage_gi_canopy_box_min(math::vec3(5.0f, -1.0f, -6.0f), 1.0f, 0.0f, held) == box_min,
          "a held canopy box stays while the eye is within half a step past its band");
    check(get_foliage_gi_canopy_box_min(math::vec3(21.0f, 5.0f, -3.0f), 1.0f, 0.0f, held) == math::vec3(-112.0f, -64.0f, -136.0f) &&
              get_foliage_gi_canopy_box_min(math::vec3(10.0f, 5.0f, -13.0f), 1.0f, 0.0f, held) == math::vec3(-120.0f, -64.0f, -144.0f),
          "and moves to the eye's band once the eye goes farther");
    check(get_foliage_gi_canopy_box_min(math::vec3(14.0f, 5.0f, -3.0f), 1.0f, 0.0f, hpp::optional<math::vec3>(math::vec3(-112.0f, -64.0f, -136.0f))).x ==
              -112.0f,
          "an eye back across the edge it crossed keeps the box it moved to");
    check(get_foliage_gi_canopy_box_min(math::vec3(10.0f, 400.0f, -3.0f), 100.0f, 180.0f, held).y == 96.0f &&
              get_foliage_gi_canopy_box_min(math::vec3(0.0f, 1000.0f, 0.0f), 0.0f, 500.0f, hpp::optional<math::vec3>(math::vec3(0.0f, 232.0f, 0.0f))).y ==
                  376.0f,
          "a held box still holds every canopy that fits, and stays between the canopies' heights");
    // An eye wandering at random stays well inside the box it holds: 124 to 140 m from its corner across, 60 to 76 m up.
    hpp::optional<math::vec3> wandering;
    math::vec3 eye(3.0f, 7.0f, -2.0f);
    bool stays_inside = true;
    for(int step = 0; step < 2000; ++step)
    {
        eye += math::vec3(std::sin(float(step) * 1.7f) * 3.0f, std::sin(float(step) * 0.9f) * 2.0f, std::cos(float(step) * 1.3f) * 3.0f);
        wandering = get_foliage_gi_canopy_box_min(eye, 1.0f, 0.0f, wandering);
        const math::vec3 inside = eye - *wandering;
        stays_inside = stays_inside && inside.x >= 124.0f && inside.x < 140.0f && inside.z >= 124.0f && inside.z < 140.0f && inside.y >= 60.0f &&
                       inside.y < 76.0f;
    }
    check(stays_inside, "an eye that keeps its box stays within a step of the box's centre");

    // The cells planned: those holding a type with a canopy whose reach comes into the box.
    foliage_store store;
    std::vector<foliage_placement> plants;
    for(int i = 0; i < 70; ++i)
    {
        // 70 trees in the first cell, two chunks of them.
        plants.push_back(make_plant(math::vec3(1.0f + float(i % 10) * 2.0f, 0.0f, 1.0f + float(i / 10) * 2.0f), 0.0f, 1.0f, 0));
    }
    // Grass alone in the next cell, and a tree far away.
    plants.push_back(make_plant(math::vec3(40.0f, 0.0f, 1.0f), 0.0f, 1.0f, 1));
    plants.push_back(make_plant(math::vec3(300.0f, 0.0f, 300.0f), 0.0f, 1.0f, 0));
    // A tree just outside the box whose canopy reaches into it.
    plants.push_back(make_plant(math::vec3(1.0f, 0.0f, -40.0f), 0.0f, 2.0f, 0));
    store.add(plants);
    auto infos = make_infos(store);
    // Each cell in a slot of its own in the GPU store, as foliage_gpu_store places them.
    std::vector<uint32_t> slots;
    for(size_t c = 0; c < infos.size(); ++c)
    {
        slots.push_back(uint32_t(c) * 1024u);
    }
    const math::bbox box(math::vec3(-10.0f, -10.0f, -36.0f), math::vec3(80.0f, 30.0f, 30.0f));
    std::vector<foliage_cull_chunk> chunks;
    const auto planned_cells = plan_foliage_reaching_box(store, infos, &slots, math::mat4(1.0f), box, {3.0f, 0.0f}, chunks);
    const auto& filled = planned_cells.filled;
    uint32_t planned = 0;
    for(const auto& chunk : chunks)
    {
        planned += chunk.count;
    }
    check(chunks.size() == 3 && planned == 71,
          "the canopy plans the cells of the trees whose canopies reach the box, the far tree's and the grass's left out");
    // The trees stand at height 0: those of scale 1 reach 3 m, the one of scale 2 6 m.
    check(filled.is_populated() && filled.min.y <= -6.0f && filled.min.y > -7.0f && filled.max.y >= 6.0f && filled.max.y < 7.0f,
          "the plan answers the heights the planned cells' canopies can fill");
    std::vector<foliage_cull_chunk> none;
    const auto unreached = plan_foliage_reaching_box(store, infos, &slots, math::mat4(1.0f), math::bbox(math::vec3(1000.0f), math::vec3(1100.0f)), {3.0f, 0.0f}, none);
    check(!unreached.filled.is_populated() && unreached.hash == 0 && none.empty(), "a box no canopy reaches plans nothing and spans no height");

    // The planned cells' content: an edit of a cell no canopy of the box comes from leaves it, one of a planned cell
    // changes it, so only the latter rebuilds the volume.
    check(planned_cells.hash != 0, "the plan answers the content of the cells it planned");
    std::vector<foliage_placement> far_plant = {make_plant(math::vec3(302.0f, 0.0f, 302.0f), 0.0f, 1.0f, 0)};
    store.add(far_plant);
    infos = make_infos(store);
    std::vector<foliage_cull_chunk> replanned;
    check(infos.size() == slots.size() &&
              plan_foliage_reaching_box(store, infos, &slots, math::mat4(1.0f), box, {3.0f, 0.0f}, replanned).hash == planned_cells.hash &&
              replanned.size() == chunks.size(),
          "a plant added to a cell whose canopies stay out of the box leaves the planned cells' content as it was");
    std::vector<foliage_placement> near_plant = {make_plant(math::vec3(3.0f, 0.0f, 25.0f), 0.0f, 1.0f, 0)};
    store.add(near_plant);
    infos = make_infos(store);
    check(infos.size() == slots.size() &&
              plan_foliage_reaching_box(store, infos, &slots, math::mat4(1.0f), box, {3.0f, 0.0f}, replanned).hash != planned_cells.hash,
          "a plant added to a planned cell changes it");

    // What changes from frame to frame without a new plan: the component's density and its hidden plants, in any order.
    foliage_area_source source;
    const std::unordered_set<uint32_t> hidden_a = {1u, 4u};
    const std::unordered_set<uint32_t> hidden_b = {2u, 3u};
    std::unordered_set<uint32_t> hidden_c;
    hidden_c.insert(4u);
    hidden_c.insert(1u);
    const uint64_t shown = get_foliage_area_draw_key(source);
    source.hidden = &hidden_a;
    const uint64_t some_hidden = get_foliage_area_draw_key(source);
    source.hidden = &hidden_c;
    const uint64_t same_hidden = get_foliage_area_draw_key(source);
    source.hidden = &hidden_b;
    const uint64_t other_hidden = get_foliage_area_draw_key(source);
    source.hidden = &hidden_a;
    source.density = 0.5f;
    const uint64_t thinned = get_foliage_area_draw_key(source);
    check(some_hidden != shown && same_hidden == some_hidden && other_hidden != some_hidden && thinned != some_hidden,
          "a source's draw key changes with its density and its hidden plants, not with the hidden set's order");
#ifdef GI_TESTS_SHADER_DIR
    // The splat counts the plants the component draws (select_foliage): those its density keeps, none hidden.
    const auto splat = read_text(std::string(GI_TESTS_SHADER_DIR) + "/foliage/cs_foliage_gi_canopy.eshader");
    check(splat.find("if(density < 1.0 && foliage_thinning_rank(w3) >= density)") != std::string::npos &&
              splat.find("if(foliage_canopy_is_hidden(w3))") != std::string::npos,
          "the canopy leaves out the plants the component's density thins out and those hidden at run time");
#endif
}

/// The canopy kernels' and GiCanopyTransmittance's math, through mirrors of their lines (the runner compiles no shader).
void test_gi_canopy_shader_math()
{
    // A crown of semi-axes 4, 2 and 3 m, turned 45 degrees about y and tilted: the voxels the splat looks through span
    // its exact half extents, the length of each row of the matrix of its semi-axes.
    const math::mat3 turn = math::mat3(math::rotate(math::mat4(1.0f), math::radians(45.0f), math::vec3(0.0f, 1.0f, 0.0f)) *
                                       math::rotate(math::mat4(1.0f), math::radians(20.0f), math::vec3(1.0f, 0.0f, 0.0f)));
    const math::vec3 axis0 = turn[0] * 4.0f;
    const math::vec3 axis1 = turn[1] * 2.0f;
    const math::vec3 axis2 = turn[2] * 3.0f;
    const math::vec3 reach = math::sqrt(axis0 * axis0 + axis1 * axis1 + axis2 * axis2);
    math::vec3 farthest(0.0f);
    for(int a = 0; a <= 180; ++a)
    {
        for(int b = 0; b < 360; ++b)
        {
            const float theta = math::radians(float(a));
            const float phi = math::radians(float(b));
            const math::vec3 unit(std::sin(theta) * std::cos(phi), std::cos(theta), std::sin(theta) * std::sin(phi));
            farthest = math::max(farthest, math::abs(axis0 * unit.x + axis1 * unit.y + axis2 * unit.z));
        }
    }
    check(math::all(math::lessThan(math::abs(reach - farthest), math::vec3(0.01f))),
          "the splat's half extents are the crown's: no voxel test is spent past it");

    // The resolve's mips on a grid of 8 x 2 x 8, whose height runs out at the first mip: each mip voxel is the mean of
    // the finest voxels it covers.
    const math::ivec3 finest(8, 2, 8);
    const auto mip_size = [&](int mip)
    {
        return math::max(math::ivec3(finest.x >> mip, finest.y >> mip, finest.z >> mip), math::ivec3(1));
    };
    const auto cover = [&](const math::ivec3& voxel, int mip)
    {
        return math::min((voxel + 1) * (1 << mip), finest) - math::min(voxel * (1 << mip), finest);
    };
    const auto index = [](const math::ivec3& voxel, const math::ivec3& size)
    {
        return size_t((voxel.z * size.y + voxel.y) * size.x + voxel.x);
    };
    std::vector<std::vector<float>> mips(1);
    for(int i = 0; i < finest.x * finest.y * finest.z; ++i)
    {
        mips[0].push_back(float((i * 37) % 11) * 0.25f);
    }
    bool are_means = true;
    for(int mip = 1; mip < 4; ++mip)
    {
        const math::ivec3 size = mip_size(mip);
        const math::ivec3 finer_size = mip_size(mip - 1);
        mips.emplace_back(size_t(size.x * size.y * size.z), 0.0f);
        for(int z = 0; z < size.z; ++z)
        {
            for(int y = 0; y < size.y; ++y)
            {
                for(int x = 0; x < size.x; ++x)
                {
                    const math::ivec3 voxel(x, y, z);
                    const math::ivec3 first = voxel * 2;
                    const math::ivec3 last = math::min(first + 1, finer_size - 1);
                    float sum = 0.0f;
                    for(int fz = first.z; fz <= last.z; ++fz)
                    {
                        for(int fy = first.y; fy <= last.y; ++fy)
                        {
                            for(int fx = first.x; fx <= last.x; ++fx)
                            {
                                const math::ivec3 finer(fx, fy, fz);
                                const math::ivec3 finer_cover = cover(finer, mip - 1);
                                sum += mips[size_t(mip - 1)][index(finer, finer_size)] * float(finer_cover.x * finer_cover.y * finer_cover.z);
                            }
                        }
                    }
                    const math::ivec3 own = cover(voxel, mip);
                    const float mean = sum / float(own.x * own.y * own.z);
                    mips[size_t(mip)][index(voxel, size)] = mean;
                    // The mean of the finest voxels it covers, counted one by one.
                    const math::ivec3 low = voxel * (1 << mip);
                    const math::ivec3 high = math::min(low + (1 << mip), finest);
                    float direct = 0.0f;
                    int count = 0;
                    for(int fz = low.z; fz < high.z; ++fz)
                    {
                        for(int fy = low.y; fy < high.y; ++fy)
                        {
                            for(int fx = low.x; fx < high.x; ++fx)
                            {
                                direct += mips[0][index(math::ivec3(fx, fy, fz), finest)];
                                ++count;
                            }
                        }
                    }
                    are_means = are_means && std::abs(mean - direct / float(count)) < 1e-4f;
                }
            }
        }
    }
    check(are_means, "each mip voxel holds the mean of the finest voxels it covers, past the mip the height runs out at");

    // The ray's samples: a texel each, at most GI_CANOPY_STEPS, over its stretch between the canopies' heights.
    const auto steps = [](float length, float voxel)
    {
        return std::clamp(std::ceil(length / voxel), 1.0f, 8.0f);
    };
    check(steps(1.0f, 2.0f) == 1.0f && steps(5.0f, 2.0f) == 3.0f && steps(300.0f, 2.0f) == 8.0f,
          "a short ray takes a sample a texel, a long one GI_CANOPY_STEPS");
#ifdef GI_TESTS_SHADER_DIR
    const std::string shaders = GI_TESTS_SHADER_DIR;
    const auto kernels = read_text(shaders + "/foliage/cs_foliage_gi_canopy.eshader");
    const auto tracer = read_text(shaders + "/gi/gi_canopy.sh");
    check(kernels.find("vec3 reach = sqrt(axis0 * axis0 + axis1 * axis1 + axis2 * axis2);") != std::string::npos,
          "the splat's half extents are the mirror's");
    check(kernels.find("return min((_voxel + ivec3(1, 1, 1)) << _mip, finest) - min(_voxel << _mip, finest);") != std::string::npos &&
              kernels.find("ivec3 last = min(first + ivec3(1, 1, 1), finer_size - ivec3(1, 1, 1));") != std::string::npos &&
              kernels.find("sum += mean * float(finer_cover.x * finer_cover.y * finer_cover.z);") != std::string::npos &&
              kernels.find("extinction = sum / float(cover.x * cover.y * cover.z);") != std::string::npos,
          "the resolve's means are the mirror's");
    check(tracer.find("float steps = clamp(ceil((t_end - t_start) * u_gi_canopy_params.x), 1.0, float(GI_CANOPY_STEPS));") != std::string::npos &&
              tracer.find("vec3 to_low = (vec3(0.0, u_gi_canopy_params.z, 0.0) - origin) * inverse;") != std::string::npos &&
              tracer.find("vec3 to_high = (vec3(1.0, u_gi_canopy_params.w, 1.0) - origin) * inverse;") != std::string::npos,
          "the tracer's samples and stretch are the mirror's");
#endif
}

void test_canopy_occlusion()
{
    const math::bbox canopy(math::vec3(-2.0f, 3.0f, -1.0f), math::vec3(2.0f, 7.0f, 1.0f));
    foliage_type type;
    const auto none = get_foliage_type_canopy(type, canopy);
    check(none[0] == math::vec4(0.0f) && none[1] == math::vec4(0.0f) && foliage_type_draw{}.canopy == none,
          "a new type darkens no canopy: its uniform is all 0");
    check(get_canopy_light(none, canopy.get_center()) == 1.0f, "and all the ambient light reaches every point");

    type.canopy_occlusion = 0.75f;
    const auto values = get_foliage_type_canopy(type, canopy);
    check(values[0] == math::vec4(0.0f, 5.0f, 0.0f, -2.0f) && values[1] == math::vec4(0.5f, 0.5f, 1.0f, 0.0f),
          "the uniform holds the canopy's centre, the log2 of the light at its middle and one over its radii");
    check_near(get_canopy_light(values, canopy.get_center()), 0.25f, 1e-6f, "a Canopy Occlusion of three quarters leaves a quarter at the middle");
    check_near(get_canopy_light(values, math::vec3(1.0f, 5.0f, 0.0f)), 0.5f, 1e-6f,
               "half way out the light falls off as through an even canopy: half of it is lost");
    check(get_canopy_light(values, math::vec3(2.0f, 5.0f, 0.0f)) == 1.0f && get_canopy_light(values, math::vec3(0.0f, 8.0f, 0.0f)) == 1.0f,
          "on the canopy's surface and past it all the light reaches");
    type.use_impostor = true;
    check(get_foliage_type_canopy(type, canopy) == values, "a type that draws an impostor darkens its canopy too: the impostor works it out");

    check(get_foliage_type_canopy(type, math::bbox{}) == none, "a mesh without leaf cards has no canopy to darken");
    type.canopy_occlusion = 2.0f;
    check_near(get_foliage_type_canopy(type, canopy)[0].w, std::log2(1.0f - FOLIAGE_MAX_CANOPY_OCCLUSION), 1e-6f,
               "a Canopy Occlusion past the most is held to it");
    type.canopy_occlusion = -1.0f;
    check(get_foliage_type_canopy(type, canopy) == none, "a negative Canopy Occlusion darkens nothing");
    type.canopy_occlusion = std::numeric_limits<float>::quiet_NaN();
    check(get_foliage_type_canopy(type, canopy) == none, "a Canopy Occlusion that is not a number darkens nothing");
#ifdef GI_TESTS_SHADER_DIR
    // The plant's vertices and its impostor's pixels read the light at their point in the mesh's root space; the
    // G-buffer takes it as occlusion, the mesh's from v_lod_params.w.
    const std::string shaders = GI_TESTS_SHADER_DIR;
    const auto include = read_text(shaders + "/foliage/foliage_canopy.sh");
    const auto vertex = read_text(shaders + "/deferred_geom/vs_deferred_geom.sh");
    const auto pixel = read_text(shaders + "/material_graph/fs_material_graph_gbuffer.sh");
    const auto surface = read_text(shaders + "/material_graph/mg_gbuffer.sh");
    const auto impostor = read_text(shaders + "/foliage/fs_foliage_impostor.eshader");
    const auto forward = read_text(shaders + "/material_graph/fs_material_graph_forward.sh");
    check(include.find("float depth = 1.0 - saturate(length((_point - u_foliage_canopy[0].xyz) * u_foliage_canopy[1].xyz));") !=
                  std::string::npos &&
              include.find("return exp2(u_foliage_canopy[0].w * depth);") != std::string::npos,
          "the shaders' canopy light is the mirror's");
    check(vertex.find("foliage_canopy_light(mul(u_foliage_node, vec4(a_position, 1.0)).xyz)") != std::string::npos &&
              surface.find("gbuffer.ambient_occlusion = saturate(s.ambient_occlusion);") != std::string::npos &&
              pixel.find("gbuffer.ambient_occlusion *= v_lod_params.w;") != std::string::npos &&
              impostor.find("gbuffer.ambient_occlusion = foliage_canopy_light(v_obj_pos + ray * along);") != std::string::npos &&
              forward.find("saturate(s.ambient_occlusion) * v_lod_params.w,") != std::string::npos,
          "a plant's vertices, its impostor's surface and its leaves drawn after the lighting take their light from the "
          "canopy, as occlusion");
#endif
}

/// @p value saved and loaded again through archives @p Out and @p In.
template<typename Out, typename In, typename T>
auto round_trip(const T& value) -> T
{
    std::stringstream stream;
    {
        Out ar(stream);
        try_save(ar, ser20::make_nvp("value", value));
    }
    T loaded{};
    In ar(stream);
    try_load(ar, ser20::make_nvp("value", loaded));
    return loaded;
}

void test_wind_round_trips()
{
    wind_component wind;
    wind.direction = 123.0f;
    wind.speed = 7.5f;
    wind.gust_strength = 0.3f;
    wind.gust_size = 42.0f;
    wind.turbulence = 0.9f;
    wind.clock = 12.0f;
    const auto same = [&](const wind_component& loaded)
    {
        return loaded.direction == wind.direction && loaded.speed == wind.speed && loaded.gust_strength == wind.gust_strength &&
               loaded.gust_size == wind.gust_size && loaded.turbulence == wind.turbulence && loaded.clock == 0.0f;
    };
    check(same(round_trip<ser20::oarchive_associative_t, ser20::iarchive_associative_t>(wind)), "a Wind keeps its values in a scene file, not its clock");
    check(same(round_trip<ser20::oarchive_binary_t, ser20::iarchive_binary_t>(wind)), "a Wind keeps its values in a binary document, not its clock");

    foliage_type type;
    type.wind_bend = 0.7f;
    type.wind_flutter = 0.2f;
    type.wind_distance = 80.0f;
    type.wind_stiffness = 0.4f;
    type.wind_branch = 0.6f;
    type.interaction_mode = foliage_interaction_mode::custom;
    type.interaction_amount = 0.8f;
    const auto loaded = round_trip<ser20::oarchive_associative_t, ser20::iarchive_associative_t>(type);
    check(loaded.wind_bend == 0.7f && loaded.wind_flutter == 0.2f && loaded.wind_distance == 80.0f &&
              loaded.wind_stiffness == 0.4f && loaded.wind_branch == 0.6f &&
              loaded.interaction_mode == foliage_interaction_mode::custom && loaded.interaction_amount == 0.8f,
          "a Foliage Type keeps how it sways and how far bodies lay it over");
    const auto binary_type = round_trip<ser20::oarchive_binary_t, ser20::iarchive_binary_t>(type);
    check(binary_type.wind_stiffness == 0.4f && binary_type.wind_branch == 0.6f &&
              binary_type.interaction_mode == foliage_interaction_mode::custom &&
              binary_type.interaction_amount == 0.8f,
          "a Foliage Type keeps how stiff it stands, how its branches sway and how far bodies lay it over in a binary "
          "document");
    const auto automatic = round_trip<ser20::oarchive_binary_t, ser20::iarchive_binary_t>(foliage_type{});
    check(automatic.interaction_mode == foliage_interaction_mode::automatic &&
              automatic.collision == foliage_collision::automatic,
          "a Foliage Type keeps Auto Interaction and Auto Collision");

    // A type saved with one Interaction value and no mode: above 0 it is that Custom amount, and 0 is Auto. Without a
    // Collision it works its collision out, and None stays None.
    const auto load_type = [](const std::string& values)
    {
        foliage_type type_loaded;
        const bool is_read =
            serialization::load_from_document("{\"foliage_type\": {" + values + "}}", "foliage_type", type_loaded);
        require(is_read, "the test's Foliage Type document loads");
        return type_loaded;
    };
    const auto bent_type = load_type("\"interaction\": 0.7");
    check(bent_type.interaction_mode == foliage_interaction_mode::custom && bent_type.interaction_amount == 0.7f,
          "a type saved with an Interaction above 0 keeps it as its Custom amount");
    check(load_type("\"interaction\": 0.0").interaction_mode == foliage_interaction_mode::automatic,
          "a type saved with an Interaction of 0 works it out");
    check(load_type("\"wind_bend\": 1.0").collision == foliage_collision::automatic,
          "a type saved without a Collision works it out");
    check(load_type("\"collision\": 0").collision == foliage_collision::none,
          "a type saved with Collision None keeps it");
    check(load_type("\"interaction_mode\": 0, \"interaction\": 0.7").interaction_mode ==
              foliage_interaction_mode::automatic,
          "a type saved with a mode keeps it, whatever an Interaction value beside it says");

    // An edit carried to another selected type reaches only what it changed: the other keeps its own Interaction and
    // Collision, and takes them when the edit changes them.
    const foliage_type before;
    foliage_type edited = before;
    edited.density = 9.0f;
    foliage_type other;
    other.interaction_mode = foliage_interaction_mode::custom;
    other.interaction_amount = 0.0f;
    other.collision = foliage_collision::none;
    serialization::apply_edit(before, edited, "foliage_type", other);
    check(other.density == 9.0f && other.interaction_mode == foliage_interaction_mode::custom &&
              other.interaction_amount == 0.0f && other.collision == foliage_collision::none,
          "an edit of the density carried to another type leaves its Interaction and Collision as they are");
    edited.interaction_mode = foliage_interaction_mode::custom;
    edited.interaction_amount = 0.4f;
    edited.collision = foliage_collision::trunk;
    foliage_type third;
    third.wind_bend = 0.5f;
    serialization::apply_edit(before, edited, "foliage_type", third);
    check(
        third.interaction_mode == foliage_interaction_mode::custom && third.interaction_amount == 0.4f &&
            third.collision == foliage_collision::trunk && third.density == 9.0f && third.wind_bend == 0.5f,
        "an edit carried to another type gives it the Interaction and Collision it sets, and the other keeps the rest");

    // A Foliage component's master switches.
    foliage_component still;
    still.bodies_bend_plants = false;
    still.plants_collide = false;
    std::stringstream component_stream;
    {
        ser20::oarchive_associative_t ar(component_stream);
        try_save(ar, ser20::make_nvp("value", still));
    }
    foliage_component still_loaded;
    {
        ser20::iarchive_associative_t ar(component_stream);
        try_load(ar, ser20::make_nvp("value", still_loaded));
    }
    check(!still_loaded.bodies_bend_plants && !still_loaded.plants_collide,
          "a Foliage component keeps Bodies Bend Plants and Plants Collide off");
    std::stringstream binary_stream;
    {
        ser20::oarchive_binary_t ar(binary_stream);
        try_save(ar, ser20::make_nvp("value", still));
    }
    foliage_component still_binary;
    {
        ser20::iarchive_binary_t ar(binary_stream);
        try_load(ar, ser20::make_nvp("value", still_binary));
    }
    check(!still_binary.bodies_bend_plants && !still_binary.plants_collide,
          "a Foliage component keeps Bodies Bend Plants and Plants Collide off in a binary document");
    const foliage_component fresh;
    check(fresh.bodies_bend_plants && fresh.plants_collide,
          "a new Foliage component lets bodies bend its plants and its plants collide");

    // And how it thins out far away, in a scene file and a binary document.
    foliage_type thinning;
    thinning.thinning_screen_size = 0.04f;
    thinning.thinning_keep = 0.3f;
    thinning.ground_blend = 0.8f;
    thinning.base_shade = 0.6f;
    thinning.canopy_occlusion = 0.4f;
    thinning.far_impostor_screen_size = 0.015f;
    const auto kept = round_trip<ser20::oarchive_associative_t, ser20::iarchive_associative_t>(thinning);
    check(kept.thinning_screen_size == 0.04f && kept.thinning_keep == 0.3f && kept.ground_blend == 0.8f && kept.base_shade == 0.6f &&
              kept.canopy_occlusion == 0.4f && kept.far_impostor_screen_size == 0.015f,
          "a Foliage Type keeps how it thins, how dark its base and its canopy's middle are and where its impostor's far form "
          "starts");
    const auto binary = round_trip<ser20::oarchive_binary_t, ser20::iarchive_binary_t>(thinning);
    check(binary.thinning_screen_size == 0.04f && binary.thinning_keep == 0.3f && binary.ground_blend == 0.8f &&
              binary.base_shade == 0.6f && binary.canopy_occlusion == 0.4f && binary.far_impostor_screen_size == 0.015f,
          "a Foliage Type keeps how it thins, how dark its base and its canopy's middle are and where its impostor's far form "
          "starts in a binary document");

    foliage_type distant;
    distant.far_canopy = false;
    distant.impostor_far_colour = math::vec4(0.1f, 0.2f, 0.05f, 1.0f);
    const auto distant_kept = round_trip<ser20::oarchive_associative_t, ser20::iarchive_associative_t>(distant);
    const auto distant_binary = round_trip<ser20::oarchive_binary_t, ser20::iarchive_binary_t>(distant);
    check(!distant_kept.far_canopy && distant_kept.impostor_far_colour == distant.impostor_far_colour && !distant_binary.far_canopy &&
              distant_binary.impostor_far_colour == distant.impostor_far_colour,
          "a Foliage Type keeps its Far Canopy and its baked far colour, in a scene file and in a binary document");

    for(const auto collision :
        {foliage_collision::none, foliage_collision::trunk, foliage_collision::convex, foliage_collision::automatic})
    {
        foliage_type colliding;
        colliding.collision = collision;
        const auto kept = round_trip<ser20::oarchive_associative_t, ser20::iarchive_associative_t>(colliding);
        const auto binary = round_trip<ser20::oarchive_binary_t, ser20::iarchive_binary_t>(colliding);
        check(kept.collision == collision && binary.collision == collision,
              "a Foliage Type keeps its Collision, in a scene file and in a binary document");
    }
    check(foliage_type{}.collision == foliage_collision::automatic &&
              foliage_type{}.interaction_mode == foliage_interaction_mode::automatic,
          "a new Foliage Type works out how its plants collide and how far bodies lay them over");
}

/// The far canopy: the colour the impostor's bake gives it, which types join it, and its weight, the complement of the
/// plants' own fade.
void test_far_canopy()
{
    // A covered mid red texel and a half-covered green one: the colour is their mean weighed by coverage, in linear
    // space (sRGB 128 is 0.2159 linear).
    const std::vector<uint8_t> atlas = {128, 0, 0, 255, 0, 255, 0, 128, 0, 0, 255, 0};
    const math::vec4 colour = get_foliage_impostor_far_colour(atlas);
    const float half = 128.0f / 255.0f;
    const float mid_red = std::pow((128.0f / 255.0f + 0.055f) / 1.055f, 2.4f);
    check(std::abs(colour.r - mid_red / (1.0f + half)) < 1e-5f && std::abs(colour.g - half / (1.0f + half)) < 1e-5f && colour.b == 0.0f &&
              colour.a == 1.0f,
          "the far colour is the impostor's linear colour weighed by its coverage; an uncovered texel adds nothing");
    check(get_foliage_impostor_far_colour({10, 20, 30, 0}) == math::vec4(0.0f), "an impostor with no covered texel gives no far colour");

    // A tree drawn as an impostor with a baked colour joins with its crown's radius across and its top.
    foliage_type type;
    type.use_impostor = true;
    type.impostor_far_colour = math::vec4(0.1f, 0.2f, 0.05f, 1.0f);
    foliage_select_type select;
    select.is_drawn = true;
    select.radius = 6.0f;
    select.lods.cull_screen_size = 0.01f;
    select.lods.fade_width = 0.15f;
    const math::bbox crown(math::vec3(-4.0f, 5.0f, -1.0f), math::vec3(4.0f, 15.0f, 1.0f));
    const auto joined = make_foliage_far_canopy_type(type, select, crown);
    check(joined.colour == math::vec3(0.1f, 0.2f, 0.05f) && std::abs(joined.crown_radius - 2.0f) < 1e-6f && joined.crown_top == 15.0f &&
              std::abs(joined.reach - 600.0f) < 1e-3f && joined.fade_width == 0.15f && joined.max_distance == 0.0f,
          "a type in the far canopy brings its far colour, its crown's mean radius across and its top, and its cull reach");
    auto unbaked = type;
    unbaked.impostor_far_colour = math::vec4(0.0f);
    auto turned_off = type;
    turned_off.far_canopy = false;
    auto no_impostor = type;
    no_impostor.use_impostor = false;
    check(make_foliage_far_canopy_type(unbaked, select, crown).crown_radius == 0.0f &&
              make_foliage_far_canopy_type(turned_off, select, crown).crown_radius == 0.0f &&
              make_foliage_far_canopy_type(no_impostor, select, crown).crown_radius == 0.0f &&
              make_foliage_far_canopy_type(type, select, math::bbox{}).crown_radius == 0.0f,
          "a type without its baked colour, with Far Canopy off, without an impostor or without a crown stays out");

    // The weight is what the plant's own dither leaves: plant and shell add up to the whole over the fade.
    foliage_lod_table lods;
    lods.screen_sizes = {0.5f};
    lods.cull_screen_size = select.lods.cull_screen_size;
    lods.fade_width = select.lods.fade_width;
    const float focal = 1.5f;
    const float cull_distance = focal * joined.reach;
    // The plant starts to fade at one plus its fade width times its cull size.
    const float start = joined.reach / (1.0f + joined.fade_width);
    bool adds_up = true;
    for(float distance = cull_distance * 0.8f; distance <= cull_distance * 1.05f; distance += cull_distance * 0.01f)
    {
        // Within the fade band the choice's one draw dithers by its param; above it the plant is whole, below it gone.
        const float screen_size = focal * select.radius / distance;
        const auto choice = lods.choose(screen_size);
        const bool fades = screen_size < lods.cull_screen_size * (1.0f + lods.fade_width);
        const float plant = choice.count == 0 ? 0.0f : fades ? choice.draws[0].param : 1.0f;
        const float shell = get_foliage_far_canopy_weight(joined.reach, start, 0.0f, focal, distance);
        adds_up = adds_up && std::abs(plant + shell - 1.0f) < 0.02f;
    }
    check(adds_up, "the far canopy shows as much as the plants have faded: the two always add up to the whole");
    check(get_foliage_far_canopy_weight(joined.reach, start, 0.0f, focal, cull_distance * 0.5f) == 0.0f &&
              get_foliage_far_canopy_weight(joined.reach, start, 0.0f, focal, cull_distance * 2.0f) == 1.0f &&
              get_foliage_far_canopy_weight(joined.reach, start, 100.0f, focal, 150.0f) == 1.0f &&
              get_foliage_far_canopy_weight(0.0f, 0.0f, 0.0f, focal, 1.0e6f) == 0.0f,
          "no shell where the plants draw whole, all of it past their cull or max distance, none without plants");
    // A texel's plants of other sizes: the shell rises over the band between their mean fade start and their mean cull
    // distance, the smaller of them vanishing a little before it is whole and the larger a little after.
    const float small_start = 300.0f;
    const float large_reach = 900.0f;
    check(get_foliage_far_canopy_weight(large_reach, small_start, 0.0f, focal, focal * small_start) == 0.0f &&
              get_foliage_far_canopy_weight(large_reach, small_start, 0.0f, focal, focal * large_reach) == 1.0f &&
              get_foliage_far_canopy_weight(large_reach, small_start, 0.0f, focal, focal * 500.0f) > 0.0f &&
              get_foliage_far_canopy_weight(large_reach, small_start, 0.0f, focal, focal * 500.0f) < 1.0f,
          "among plants of other sizes the shell rises from their mean fade start to their mean cull");

    // The cover: a cell of forest 100 m on a side, its plants starting to fade at 200 m from a view of focal 1.5.
    foliage_far_canopy_cover cover;
    cover.corner = math::vec2(0.0f);
    cover.size = 100.0f * float(FOLIAGE_FAR_CANOPY_COVER);
    cover.start.assign(size_t(FOLIAGE_FAR_CANOPY_COVER) * FOLIAGE_FAR_CANOPY_COVER, std::numeric_limits<float>::infinity());
    cover.cap = cover.start;
    cover.start[0] = 200.0f / focal;
    const math::bbox patch(math::vec3(10.0f, 0.0f, 10.0f), math::vec3(60.0f, 30.0f, 60.0f));
    const math::bbox elsewhere(math::vec3(510.0f, 0.0f, 510.0f), math::vec3(560.0f, 30.0f, 560.0f));
    check(!can_show_foliage_far_canopy(cover, patch, math::vec3(0.0f), focal) &&
              can_show_foliage_far_canopy(cover, patch, math::vec3(-300.0f, 0.0f, -300.0f), focal) &&
              !can_show_foliage_far_canopy(cover, elsewhere, math::vec3(-3000.0f, 0.0f, -3000.0f), focal),
          "the shell draws a patch over plants that have started to fade, not one nearer, nor one without plants");
    cover.cap[0] = 100.0f;
    check(can_show_foliage_far_canopy(cover, patch, math::vec3(-60.0f, 0.0f, -60.0f), focal),
          "nor does it leave a gap past a max distance nearer than the fade");

    // The cover a plan of a store makes: the cell of the store's trees, grown by their crowns and two texels, holds
    // their least fade start; a cell far from them holds none.
    foliage_store trees;
    std::vector<foliage_placement> grove;
    for(int i = 0; i < 9; ++i)
    {
        grove.push_back(make_plant(math::vec3(200.0f + float(i % 3) * 4.0f, 0.0f, 200.0f + float(i / 3) * 4.0f), 0.0f, 1.0f, 0));
    }
    trees.add(grove);
    const auto grove_infos = make_infos(trees);
    foliage_far_canopy_source source;
    source.area.store = &trees;
    source.area.cells = &grove_infos;
    source.types = {joined};
    std::vector<foliage_area_source> areas = {source.area};
    foliage_area_types area_types;
    area_types.reaches = {joined.crown_radius};
    foliage_area_plan plan;
    const math::vec2 corner(0.0f);
    const float size = 100.0f * float(FOLIAGE_FAR_CANOPY_COVER);
    plan.update(areas, {area_types}, corner, math::vec2(size));
    const auto planned = make_foliage_far_canopy_cover({source}, plan, corner, size);
    const float expected = joined.reach / (1.0f + joined.fade_width);
    check(plan.has_chunks() && std::abs(planned.start[size_t(2) * FOLIAGE_FAR_CANOPY_COVER + 2] - expected) < 1e-3f &&
              planned.start[size_t(40) * FOLIAGE_FAR_CANOPY_COVER + 40] == std::numeric_limits<float>::infinity() &&
              planned.cap[size_t(2) * FOLIAGE_FAR_CANOPY_COVER + 2] == std::numeric_limits<float>::infinity(),
          "the cover holds the least fade start of the planned plants where they stand, none elsewhere, and no max distance");
    // The trees' cell box, grown by a 2 m crown and two 8 m texels, reaches back past 200 m: the cell before it holds
    // them too, as the shell filters the texels at their edge.
    check(std::abs(planned.start[size_t(1) * FOLIAGE_FAR_CANOPY_COVER + 1] - expected) < 1e-3f,
          "the cover reaches past the trees' crowns by the texels the shell filters");
#ifdef GI_TESTS_SHADER_DIR
    const std::string shaders = GI_TESTS_SHADER_DIR;
    const auto include = read_text(shaders + "/foliage/foliage_far_canopy.sh");
    const auto fragment = read_text(shaders + "/foliage/fs_foliage_far_canopy.eshader");
    const auto plants = read_text(shaders + "/material_graph/fs_material_graph_gbuffer.sh");
    check(include.find("if(_canopy.cap > 0.0 && _distance >= _canopy.cap)") != std::string::npos &&
              include.find("canopy.cap = inverse_cap > 1e-3 ? FAR_CANOPY_INVERSE_CAP / inverse_cap : 0.0;") != std::string::npos &&
              include.find("float over_cull = u_far_canopy_view.w * _canopy.reach / max(_distance, 1e-3);") != std::string::npos &&
              include.find("float band = max(_canopy.reach / max(_canopy.start, 1e-3) - 1.0, 1e-3);") != std::string::npos &&
              include.find("return 1.0 - saturate((over_cull - 1.0) / band);") != std::string::npos,
          "the shell's weight is the mirror's");
    const auto impostor = read_text(shaders + "/foliage/fs_foliage_impostor.eshader");
    check(fragment.find("bool is_plants = weight < 1.0 && ign16x16(gl_FragCoord.xy) <= 1.0 - weight;") != std::string::npos &&
              plants.find("float dither = ign16x16(gl_FragCoord.xy);") != std::string::npos &&
              plants.find("float threshold = mix(1.0 - abs_param, abs_param, is_positive);") != std::string::npos &&
              impostor.find("float dither = ign16x16(gl_FragCoord.xy);") != std::string::npos &&
              impostor.find("float threshold = mix(1.0 - abs(lod_param), abs(lod_param), step(0.0, lod_param));") != std::string::npos,
          "the shell leaves the pixels the plants' own dither keeps, mesh or impostor, with the same noise and threshold");
#endif
}

/// The trunk of the collision tests' plants: 0.3 m across each way from its middle, 2 m tall.
const math::bbox COLLISION_TRUNK(math::vec3(-0.3f, 0.0f, -0.3f), math::vec3(0.3f, 2.0f, 0.3f));

/// A 2 m box standing on its origin (a rock), its trunk box @p trunk (empty for none), with @p has_hull its corners as
/// its hull points and @p leaf_area of leaf cards, loaded in system memory and registered as @p name for the plants of
/// a test to collide by.
auto make_collision_mesh(const std::string& name, const math::bbox& trunk, bool has_hull = true, float leaf_area = 0.0f)
    -> asset_handle<mesh>
{
    mesh::load_data data;
    data.vertex_format.begin(bgfx::RendererType::Noop).add(bgfx::Attrib::Position, 3, bgfx::AttribType::Float).end();
    data.vertex_count = 8;
    data.vertex_data.assign(size_t(data.vertex_count) * data.vertex_format.getStride(), 0u);
    data.bbox.reset();
    for(uint32_t corner = 0; corner < 8; ++corner)
    {
        const float position[4] = {corner & 1u ? 1.0f : -1.0f, corner & 2u ? 2.0f : 0.0f, corner & 4u ? 1.0f : -1.0f, 0.0f};
        bgfx::vertexPack(position, false, bgfx::Attrib::Position, data.vertex_format, data.vertex_data.data(), corner);
        data.bbox.add_point(math::vec3(position[0], position[1], position[2]));
        if(has_hull)
        {
            data.hull_points.emplace_back(position[0], position[1], position[2]);
        }
    }
    // The six sides, two triangles each.
    const uint32_t faces[12][3] = {{0, 2, 1}, {1, 2, 3}, {4, 5, 6}, {5, 7, 6}, {0, 1, 4}, {1, 5, 4},
                                   {2, 6, 3}, {3, 6, 7}, {0, 4, 2}, {2, 4, 6}, {1, 3, 5}, {3, 7, 5}};
    for(const auto& face : faces)
    {
        auto& triangle = data.triangle_data.emplace_back();
        triangle.data_group_id = 0;
        triangle.indices[0] = face[0];
        triangle.indices[1] = face[1];
        triangle.indices[2] = face[2];
    }
    data.triangle_count = uint32_t(data.triangle_data.size());
    auto& submesh = data.submeshes.emplace_back();
    submesh.data_group_id = 0;
    submesh.vertex_start = 0;
    submesh.vertex_count = data.vertex_count;
    submesh.face_start = 0;
    submesh.face_count = data.triangle_count;
    data.trunk_bbox = trunk;
    data.canopy_leaf_area = leaf_area;
    auto made = std::make_shared<mesh>();
    if(!made->load_mesh(std::move(data), false))
    {
        return {};
    }
    auto& am = engine::context().get_cached<asset_manager>();
    const std::string key = "engine:/embedded/foliage_test/" + name + ".mesh";
    am.unload_asset<mesh>(key);
    return am.get_asset_from_instance<mesh>(key, made);
}

/// The index of the cell of @p store at grid place (@p x, @p z), which it holds.
auto get_test_cell(const foliage_store& store, int32_t x, int32_t z) -> size_t
{
    const int index = store.find_cell(x, z);
    require(index >= 0, "the test store holds the cell it reads");
    return size_t(index);
}

/// The ids of @p plants, in their order.
auto get_colliding_ids(const std::vector<foliage_colliding_plant>& plants) -> std::vector<uint32_t>
{
    std::vector<uint32_t> ids;
    for(const auto& plant : plants)
    {
        ids.push_back(plant.id);
    }
    return ids;
}

/// Which plants collide: those within the margin past what a body and the plant reach, at its height and across cells;
/// held ones a while longer; larger plants farther; thinned and hidden ones never; a moved and scaled component's
/// plants where they stand.
void test_collision_plants()
{
    foliage_store store;
    std::vector<foliage_placement> plants = {make_plant(math::vec3(5.0f, 0.0f, 5.0f)),
                                             make_plant(math::vec3(12.0f, 0.0f, 5.0f)),
                                             make_plant(math::vec3(33.0f, 0.0f, 5.0f)),
                                             make_plant(math::vec3(60.0f, 0.0f, 60.0f), 0.0f, 3.0f),
                                             make_plant(math::vec3(70.0f, 0.0f, 60.0f)),
                                             make_plant(math::vec3(100.0f, 0.0f, 100.0f), 0.0f, 1.0f, 1)};
    store.add(plants);
    foliage_collision_shape trunk;
    trunk.kind = foliage_collision::trunk;
    trunk.trunk = COLLISION_TRUNK;
    trunk.reach = 1.0f;
    // Type 1 does not collide.
    const std::vector<foliage_collision_shape> shapes = {trunk, foliage_collision_shape{}};
    const math::mat4 identity(1.0f);
    const auto find = [&](const std::vector<foliage_collision_body>& bodies,
                          const std::vector<uint32_t>& held,
                          const math::mat4& world,
                          float density,
                          const std::unordered_set<uint32_t>* hidden)
    {
        std::vector<foliage_colliding_plant> out;
        find_foliage_colliding_plants(store, world, bodies, shapes, density, hidden, held, out);
        return get_colliding_ids(out);
    };
    const auto nearby = [&](const std::vector<foliage_collision_body>& bodies, const std::vector<uint32_t>& held)
    {
        return find(bodies, held, identity, 1.0f, nullptr);
    };
    const auto awake = [](const math::vec3& position)
    {
        return foliage_collision_body{position, 0.5f};
    };
    const uint32_t first = plants[0].id;
    const std::vector<uint32_t> none;
    // An awake body 0.5 m across and plants reaching 1 m: the plants within 5.5 m collide.
    check(nearby({awake(math::vec3(5.0f, 1.0f, 9.0f))}, none) == std::vector<uint32_t>{first},
          "a body makes the plant within its margin collide, and not the one past it");
    check(nearby({awake(math::vec3(30.0f, 1.0f, 5.0f))}, none) == std::vector<uint32_t>{plants[2].id},
          "a body near a cell's edge makes the plants of the next cell collide");
    check(nearby({awake(math::vec3(5.0f, 1.0f, 13.0f))}, none).empty(), "a plant 8 m away does not start colliding");
    check(nearby({awake(math::vec3(5.0f, 1.0f, 13.0f))}, {first}) == std::vector<uint32_t>{first},
          "a plant that collides keeps colliding within twice the margin");
    check(nearby({awake(math::vec3(5.0f, 1.0f, 16.0f))}, {first}).empty(), "a plant that collides stops past twice the margin");
    check(nearby({awake(math::vec3(5.0f, 60.0f, 5.0f))}, none).empty(), "a body far above the plants makes none collide");
    check(nearby({}, {first}).empty(), "without bodies no plant collides");
    check(nearby({awake(math::vec3(60.0f, 1.0f, 67.0f)), awake(math::vec3(70.0f, 1.0f, 67.0f))}, none) == std::vector<uint32_t>{plants[3].id},
          "a plant three times larger collides three times farther from its middle");
    check(nearby({awake(math::vec3(100.0f, 0.0f, 100.0f))}, none).empty(), "a plant of a type that does not collide never does");
    const std::unordered_set<uint32_t> felled = {first};
    check(find({awake(math::vec3(5.0f, 1.0f, 6.0f))}, none, identity, 0.0f, nullptr).empty() &&
              find({awake(math::vec3(5.0f, 1.0f, 6.0f))}, none, identity, 1.0f, &felled).empty(),
          "a plant the density thins or that is hidden does not collide");
    const auto both = nearby({awake(math::vec3(8.0f, 1.0f, 5.0f))}, none);
    check(both.size() == 2 && std::is_sorted(both.begin(), both.end()), "the plants that collide come sorted by id");
    // A component moved 100 m along x and doubled: the first plant stands at (110, 0, 10) and reaches 2 m.
    const math::mat4 world = glm::scale(glm::translate(math::mat4(1.0f), math::vec3(100.0f, 0.0f, 0.0f)), math::vec3(2.0f));
    check(find({awake(math::vec3(110.0f, 1.0f, 16.0f))}, none, world, 1.0f, nullptr) == std::vector<uint32_t>{first},
          "a moved and scaled component's plants collide where they stand, as far as they reach there");
}

/// Auto Interaction and Auto Collision, worked out from the plant: whether it leans in the wind, its leaf cards, and
/// its height at the middle of its Scale Range.
void test_auto_plants()
{
    // A 2 m box without leaf cards, and the same with them.
    const auto box_mesh = make_collision_mesh("auto_box", COLLISION_TRUNK);
    const auto leafy_mesh = make_collision_mesh("auto_leafy", COLLISION_TRUNK, true, 3.0f);
    require(static_cast<bool>(box_mesh) && static_cast<bool>(leafy_mesh), "the Auto test meshes are made");
    const auto box = box_mesh.get();
    const auto leafy = leafy_mesh.get();
    const auto at_height = [](foliage_type type, float height)
    {
        type.scale_range = math::vec2(height / 2.0f);
        return type;
    };

    foliage_type grass;
    grass.mesh_asset = box_mesh;
    grass.wind_bend = 1.0f;
    check_near(get_foliage_type_height(at_height(grass, 0.5f), box->get_detail_bounds()),
               0.5f,
               1e-5f,
               "a type's height is its mesh's at the middle of its Scale Range");
    check(get_foliage_type_interaction(at_height(grass, 0.5f), box.get()) == 1.0f, "Auto lays a low plant over fully");
    check_near(get_foliage_type_interaction(at_height(grass, 2.0f), box.get()),
               0.5f,
               1e-5f,
               "Auto lays a plant 2 m tall over half as far");
    check(get_foliage_type_interaction(at_height(grass, 3.0f), box.get()) == 0.0f,
          "Auto leaves a plant as tall as a tree standing");
    auto shrub = at_height(grass, 0.5f);
    shrub.wind_bend = 0.45f;
    check(get_foliage_type_interaction(shrub, box.get()) == 1.0f,
          "Auto lays a low plant over fully however little it leans in the wind");
    shrub.wind_bend = 2.0f;
    check(get_foliage_type_interaction(shrub, box.get()) == 1.0f, "and at most fully however much");
    auto rock = at_height(grass, 0.5f);
    rock.wind_bend = 0.0f;
    check(get_foliage_type_interaction(rock, box.get()) == 0.0f,
          "Auto lays nothing over that does not lean in the wind");
    check(get_foliage_type_interaction(grass, nullptr) == 0.0f, "Auto lays nothing over before its mesh loads");
    auto set = rock;
    set.interaction_mode = foliage_interaction_mode::custom;
    set.interaction_amount = 0.3f;
    check(get_foliage_type_interaction(set, nullptr) == 0.3f,
          "a Custom Interaction is its amount, with its mesh loaded or not");
    set.interaction_amount = 4.0f;
    check(get_foliage_type_interaction(set, nullptr) == 1.0f, "a Custom Interaction is held to 1");
    set.interaction_amount = std::numeric_limits<float>::quiet_NaN();
    check(get_foliage_type_interaction(set, nullptr) == 0.0f,
          "a Custom Interaction that is no number lays nothing over");

    check(get_foliage_type_collision(at_height(grass, 3.0f), box.get()) == foliage_collision::trunk,
          "Auto makes a tree's trunk collide");
    check(get_foliage_type_collision(at_height(grass, 2.9f), box.get()) == foliage_collision::none,
          "bodies pass through a plant lower than a tree");
    auto still_tree = at_height(rock, 4.0f);
    still_tree.mesh_asset = leafy_mesh;
    check(is_foliage_type_plant(still_tree, get_foliage_plant_measures(still_tree, *leafy)) &&
              get_foliage_type_collision(still_tree, leafy.get()) == foliage_collision::trunk,
          "a tree that stands still in the wind is a plant by its leaf cards, and its trunk collides");
    check(get_foliage_type_collision(at_height(rock, 0.25f), box.get()) == foliage_collision::convex,
          "Auto makes a rock collide by its hull");
    check(get_foliage_type_collision(at_height(rock, 0.2f), box.get()) == foliage_collision::none,
          "bodies step and roll over a low stone");
    check(get_foliage_type_collision(rock, nullptr) == foliage_collision::none,
          "Auto makes nothing collide before its mesh loads");
    auto passing = at_height(rock, 1.0f);
    passing.collision = foliage_collision::none;
    auto trunked = at_height(grass, 0.5f);
    trunked.collision = foliage_collision::trunk;
    check(get_foliage_type_collision(passing, box.get()) == foliage_collision::none &&
              get_foliage_type_collision(trunked, box.get()) == foliage_collision::trunk,
          "a Collision set by hand wins over what Auto would pick");
    // A mesh as wide as the box on a trunk a fifth of its width: a tree whose leaves are part of its mesh.
    const auto narrow_mesh =
        make_collision_mesh("auto_narrow", math::bbox(math::vec3(-0.2f, 0.0f, -0.2f), math::vec3(0.2f, 1.0f, 0.2f)));
    require(static_cast<bool>(narrow_mesh), "the narrow-trunk test mesh is made");
    const auto narrow = narrow_mesh.get();
    check(has_foliage_narrow_trunk(get_foliage_plant_measures(rock, *narrow)) &&
              !has_foliage_narrow_trunk(get_foliage_plant_measures(rock, *box)),
          "a trunk a fifth of the mesh's width is narrow, three tenths is not");
    check(get_foliage_type_collision(at_height(rock, 4.0f), narrow.get()) == foliage_collision::trunk,
          "something 4 m tall on a narrow trunk collides by its trunk, not by a hull around its crown");
    check(get_foliage_type_collision(at_height(rock, 4.0f), box.get()) == foliage_collision::convex &&
              get_foliage_type_collision(at_height(rock, 2.0f), narrow.get()) == foliage_collision::convex,
          "a tall block on a wide foot and a low shape on a narrow one collide by their hulls");
    // A mesh that draws a material with the Foliage shading model is a plant, wind or none: low, bodies pass through.
    auto shaded = get_foliage_plant_measures(at_height(rock, 0.5f), *box);
    shaded.has_foliage_material = true;
    check(is_foliage_type_plant(rock, shaded) &&
              get_foliage_type_collision(at_height(rock, 0.5f), shaded) == foliage_collision::none,
          "a mesh drawn with a Foliage material is a plant without Wind Bend or leaf cards, and a low one does not "
          "collide");
    // Auto picks only a shape the mesh has: a tall plant without a trunk and a rock without a hull do not collide.
    const auto bare_mesh = make_collision_mesh("auto_bare", math::bbox{}, false);
    require(static_cast<bool>(bare_mesh), "the bare test mesh is made");
    const auto bare = bare_mesh.get();
    check(get_foliage_type_collision(at_height(grass, 4.0f), bare.get()) == foliage_collision::none &&
              get_foliage_type_collision(at_height(rock, 1.0f), bare.get()) == foliage_collision::none,
          "Auto picks no trunk or hull the mesh's compile did not find");
    check(foliage_type{}.interaction_amount == 0.0f,
          "a type switched to Custom lays nothing over until its amount is set");
    auto loading = get_foliage_plant_measures(at_height(rock, 1.0f), *box);
    loading.are_materials_loaded = false;
    check(get_foliage_type_collision(at_height(rock, 1.0f), loading) == foliage_collision::none,
          "a rock collides by its hull only once its materials have loaded and tell it is no plant");
    const auto unmeasured = std::make_shared<mesh>();
    check(get_foliage_type_interaction(at_height(grass, 0.5f), unmeasured.get()) == 0.0f &&
              get_foliage_type_collision(at_height(rock, 1.0f), unmeasured.get()) == foliage_collision::none,
          "a mesh that measures nothing, as one that failed to load, lays nothing over and collides with nothing");
    const auto hull = make_foliage_collision_shape(at_height(rock, 1.0f), box.get());
    check(hull.kind == foliage_collision::convex && hull.hull == box_mesh,
          "a rock with Auto Collision collides by its mesh's hull");
    check(get_foliage_type_sway(at_height(grass, 2.0f), math::vec4(0.0f), box.get()).z == 0.5f,
          "a plant sways by the bend Auto works out for it");

    // Whether bodies lay a component's plants over: its switch, and a type of it that Auto lays over.
    auto& am = engine::context().get_cached<asset_manager>();
    const auto register_type = [&](const std::string& name, const foliage_type& type)
    {
        const std::string key = "engine:/embedded/foliage_test/" + name + ".foliage";
        am.unload_asset<foliage_type>(key);
        return am.get_asset_from_instance<foliage_type>(key, std::make_shared<foliage_type>(type));
    };
    const auto grass_type = register_type("auto_grass", at_height(grass, 0.5f));
    const auto rock_type = register_type("auto_rock", rock);
    foliage_component meadow;
    meadow.set_types({rock_type, grass_type});
    check(lays_foliage_plants_over(meadow), "bodies lay over the plants of a component with a type Auto lays over");
    meadow.bodies_bend_plants = false;
    check(!lays_foliage_plants_over(meadow), "bodies lay over no plant of a component with Bodies Bend Plants off");
    foliage_component stones;
    stones.set_types({rock_type});
    check(!lays_foliage_plants_over(stones), "bodies lay over no plant of a component whose types stand still");
}

/// What a colliding plant gets: its type's shape, where it is drawn, turned and scaled as drawn.
void test_collision_colliders()
{
    const auto rock_mesh = make_collision_mesh("collision_rock", COLLISION_TRUNK);
    require(static_cast<bool>(rock_mesh), "the collision test mesh is made");
    const auto rock = rock_mesh.get();

    foliage_type grass;
    grass.mesh_asset = rock_mesh;
    grass.collision = foliage_collision::none;
    foliage_type tree = grass;
    tree.collision = foliage_collision::trunk;
    foliage_type boulder = grass;
    boulder.collision = foliage_collision::convex;
    check(make_foliage_collision_shape(grass, rock.get()).kind == foliage_collision::none, "a type that does not collide has no shape");
    check(make_foliage_collision_shape(tree, nullptr).kind == foliage_collision::none, "a type without its mesh has no shape");
    const auto trunk = make_foliage_collision_shape(tree, rock.get());
    check(trunk.kind == foliage_collision::trunk && trunk.trunk.min == COLLISION_TRUNK.min && trunk.trunk.max == COLLISION_TRUNK.max &&
              !trunk.hull,
          "a Trunk type collides by its mesh's trunk");
    check_near(trunk.reach, math::length(math::vec3(0.3f, 2.0f, 0.3f)), 1e-5f, "a trunk reaches as far as its box's farthest corner");
    const auto hull = make_foliage_collision_shape(boulder, rock.get());
    check(hull.kind == foliage_collision::convex && hull.hull == rock_mesh && !hull.trunk.is_populated(),
          "a Convex type collides by its mesh's hull");
    check_near(hull.reach, math::length(math::vec3(1.0f, 2.0f, 1.0f)), 1e-5f, "a hull reaches as far as its mesh's farthest corner");
    const auto unmeasured = make_collision_mesh("collision_unmeasured", math::bbox{}, false);
    check(make_foliage_collision_shape(tree, unmeasured.get().get()).kind == foliage_collision::none &&
              make_foliage_collision_shape(boulder, unmeasured.get().get()).kind == foliage_collision::none,
          "a type whose mesh's compile found no trunk or no hull points has no shape to collide by");

    foliage_store store;
    std::vector<foliage_placement> plants;
    for(int index = 0; index < 60; ++index)
    {
        plants.push_back(make_plant(math::vec3(float(index % 8) * 3.0f + 1.0f, 0.5f, float(index / 8) * 3.0f + 1.0f),
                                    float(index) * 0.7f,
                                    0.5f + float(index % 5) * 0.25f,
                                    uint16_t(index % 3)));
    }
    store.add(plants);
    const std::vector<foliage_collision_shape> shapes = {make_foliage_collision_shape(grass, rock.get()), trunk, hull};
    const math::mat4 world = glm::rotate(glm::translate(math::mat4(1.0f), math::vec3(10.0f, 2.0f, -4.0f)), 0.4f, math::vec3(0.0f, 1.0f, 0.0f));
    // A body reaching over every plant.
    const std::vector<foliage_collision_body> everywhere = {{math::vec3(20.0f, 2.0f, 6.0f), 100.0f}};
    std::vector<foliage_colliding_plant> found;
    find_foliage_colliding_plants(store, world, everywhere, shapes, 1.0f, nullptr, {}, found);
    size_t colliding = 0;
    bool placed = true;
    for(const auto& plant : plants)
    {
        if(plant.type == 0)
        {
            continue;
        }
        ++colliding;
        const auto match = std::find_if(found.begin(), found.end(), [&](const foliage_colliding_plant& c) { return c.id == plant.id; });
        if(match == found.end())
        {
            placed = false;
            continue;
        }
        const auto& cell = store.get_cells()[match->cell];
        const auto collider = make_foliage_collider(store, *match, world, shapes[plant.type]);
        const auto drawn = foliage_to_world(world, store.decode(cell, cell.instances[match->instance]));
        placed = placed && collider.id == plant.id && math::length(collider.position - drawn.position) < 1e-4f &&
                 std::abs(collider.scale - drawn.scale) < 1e-5f && std::abs(math::dot(collider.rotation, drawn.rotation)) > 0.99999f &&
                 (plant.type == 1 ? collider.trunk.is_populated() && !collider.hull : collider.hull == rock_mesh && !collider.trunk.is_populated());
    }
    check(found.size() == colliding && colliding > 0 && placed,
          "each colliding plant gets its type's shape where it is drawn, turned and scaled as drawn; the others none");
}

/// What a ray cast from @p origin along @p direction for 30 m hits, as an entity and a distance; a null entity and -1 for
/// nothing.
auto cast_test_ray(physics_backend& backend, const math::vec3& origin, const math::vec3& direction) -> std::pair<entt::entity, float>
{
    const auto hit = backend.ray_cast(origin, direction, 30.0f, -1, false);
    return hit ? std::make_pair(hit->entity, hit->distance) : std::make_pair(entt::entity{entt::null}, -1.0f);
}

/// A trunk collider is a capsule in the trunk's box at the plant's scale and a hull the mesh's hull: rays
/// hit them reporting the Foliage entity, a body rests on the hull, and taking them away clears the way.
void test_collision_in_play(rtti::context& ctx)
{
    const auto rock_mesh = make_collision_mesh("collision_in_play_rock", COLLISION_TRUNK);
    require(static_cast<bool>(rock_mesh), "the collision test mesh is made");
    auto& registry = *ctx.get_cached<ecs>().get_scene().registry;
    auto backend = create_physics_backend();
    backend->init();
    const math::vec3 origin(3000.0f, 0.0f, 3000.0f);
    auto plants = scene::create_entity(registry, "plants");
    (void)plants.get_or_emplace<active_component>();
    auto ball = scene::create_entity(registry, "ball");
    ball.get<transform_component>().set_position_global(origin + math::vec3(10.0f, 5.0f, 0.0f));
    (void)ball.get_or_emplace<active_component>();
    auto& body = ball.emplace<physics_component>();
    body.set_body_type(rigidbody_type::dynamic);
    body.set_is_using_gravity(true);
    physics_compound_shape compound;
    physics_sphere_shape sphere;
    sphere.radius = 0.5f;
    compound.shape = sphere;
    body.set_shapes({compound});
    contact_recorder heard;
    heard.hear(ball);
    backend->set_contact_listener(heard);
    backend->on_play_begin(ctx);

    physical_foliage_collider tree;
    tree.id = 7;
    tree.position = origin;
    tree.scale = 2.0f;
    tree.trunk = COLLISION_TRUNK;
    physical_foliage_collider rock;
    rock.id = 9;
    rock.position = origin + math::vec3(10.0f, 0.0f, 0.0f);
    rock.rotation = math::angleAxis(0.3f, math::vec3(0.0f, 1.0f, 0.0f));
    rock.hull = rock_mesh;
    backend->update_foliage_colliders(plants, {tree, rock}, {});
    const delta_t dt(1.0f / 60.0f);
    const auto step = [&](int count)
    {
        for(int i = 0; i < count; ++i)
        {
            backend->sync_to_physics(ctx, dt);
            backend->simulate(dt);
            backend->sync_from_physics(ctx);
            backend->dispatch_contacts(ctx);
        }
    };
    step(1);
    const math::vec3 along_x(1.0f, 0.0f, 0.0f);
    const auto trunk_hit = cast_test_ray(*backend, origin + math::vec3(-5.0f, 1.0f, 0.0f), along_x);
    check(trunk_hit.first == plants.entity(), "a ray hits a trunk and reports the Foliage entity");
    check_near(trunk_hit.second, 4.4f, 0.02f, "a trunk is as wide as its box at the plant's scale");
    check(cast_test_ray(*backend, origin + math::vec3(-5.0f, 4.5f, 0.0f), along_x).first != plants.entity(),
          "a ray over the trunk's top passes");
    const auto rock_hit = cast_test_ray(*backend, origin + math::vec3(5.0f, 1.0f, 0.0f), along_x);
    check(rock_hit.first == plants.entity(), "a ray hits a rock's hull and reports the Foliage entity");
    // The rock's face toward the ray is turned 0.3 radians: the ray meets it 1 / cos(0.3) m before the rock's middle.
    check_near(rock_hit.second, 5.0f - 1.0f / std::cos(0.3f), 0.03f, "a rock's hull stands where the plant is turned");
    step(180);
    check_near(ball.get<transform_component>().get_position_global().y - origin.y, 2.5f, 0.03f,
               "a ball dropped on a rock rests on its hull");
    check(heard.count_begun(ball, plants) >= 1, "and hears of the Foliage entity it landed on");
    check_eq(heard.count_begun(ball, plants) - heard.count_ended(ball, plants), 1,
             "which it still touches at rest");
    // The ball has fallen asleep on the rock: taking the rock's collider away wakes it, and it falls.
    backend->update_foliage_colliders(plants, {}, {rock.id});
    step(60);
    check(ball.get<transform_component>().get_position_global().y - origin.y < 0.0f,
          "a ball asleep on a rock falls once the rock's collider goes");
    check_eq(heard.count_begun(ball, plants) - heard.count_ended(ball, plants), 0,
             "and hears that the contact ended");
    backend->update_foliage_colliders(plants, {rock}, {});
    // A plant that has its collider, sent again 1 m along x, is moved there.
    physical_foliage_collider moved = tree;
    moved.position = origin + math::vec3(1.0f, 0.0f, 0.0f);
    backend->update_foliage_colliders(plants, {moved}, {});
    check_near(cast_test_ray(*backend, origin + math::vec3(-5.0f, 1.0f, 0.0f), along_x).second, 5.4f, 0.02f,
               "a plant sent again where it stands now is moved there");
    backend->update_foliage_colliders(plants, {tree}, {});

    backend->update_foliage_colliders(plants, {}, {tree.id});
    const auto passed = cast_test_ray(*backend, origin + math::vec3(-5.0f, 1.0f, 0.0f), along_x);
    check(passed.first == plants.entity() && passed.second > 10.0f, "a plant taken away lets a ray pass to the next");
    backend->remove_foliage_colliders(plants);
    check(cast_test_ray(*backend, origin + math::vec3(5.0f, 1.0f, 0.0f), along_x).first != plants.entity(),
          "taking a component's colliders away takes every one");

    backend->on_play_end(ctx);
    scene::destroy_entity(ball);
    scene::destroy_entity(plants);
    backend->deinit();
}

/// The nav mesh counts a component's plants wherever they reach: each is as large as the component's longest axis makes
/// it, along the short ones too.
void test_nav_bounds_hold_plants(rtti::context& ctx)
{
    const auto trunk_mesh = make_collision_mesh("nav_bounds_tree", COLLISION_TRUNK);
    require(static_cast<bool>(trunk_mesh), "the collision test mesh is made");
    auto& am = ctx.get_cached<asset_manager>();
    auto tree = std::make_shared<foliage_type>();
    tree->mesh_asset = trunk_mesh;
    tree->collision = foliage_collision::trunk;
    const std::string type_key = "engine:/embedded/foliage_test/nav_bounds_tree.foliage";
    const std::string store_key = "engine:/embedded/foliage_test/nav_bounds.finst";
    am.unload_asset<foliage_type>(type_key);
    am.unload_asset<foliage_store>(store_key);
    auto store = std::make_shared<foliage_store>();
    std::vector<foliage_placement> plants = {make_plant(math::vec3(2.0f, 0.0f, 0.0f)), make_plant(math::vec3(9.0f, 0.0f, 5.0f))};
    store->add(plants);

    auto& registry = *ctx.get_cached<ecs>().get_scene().registry;
    auto forest = scene::create_entity(registry, "nav bounds forest");
    forest.get<transform_component>().set_scale_global(math::vec3(1.0f, 1.0f, 4.0f));
    (void)forest.get_or_emplace<active_component>();
    auto& component = forest.emplace<foliage_component>();
    component.set_types({am.get_asset_from_instance<foliage_type>(type_key, tree)});
    component.set_store(am.get_asset_from_instance<foliage_store>(store_key, store));

    std::vector<nav_source> sources;
    nav_gather_settings settings;
    settings.wait_for_assets = true;
    gather_nav_sources(forest, settings, sources);
    const auto source = std::find_if(sources.begin(),
                                     sources.end(),
                                     [](const nav_source& item)
                                     {
                                         return item.kind == nav_source_kind::foliage;
                                     });
    require(source != sources.end(), "the plants are gathered for the nav mesh");
    const auto trunk = source->foliage->shapes.front().trunk;
    bool holds = trunk.is_populated();
    for(const auto& plant : store->decode_cell(0))
    {
        const math::mat4 matrix = get_foliage_plant_matrix(foliage_to_world(source->world, plant));
        for(const auto& corner : trunk.get_corners())
        {
            holds = holds && source->bounds.contains_point(math::vec3(matrix * math::vec4(corner, 1.0f)), 1e-3f);
        }
    }
    check(holds, "the bounds of a stretched component's plants hold each plant's trunk");
    scene::destroy_entity(forest);
}

/// The colliders follow the bodies: the plants near a ball collide and the far ones do not; the ball moved away takes
/// them along; a felled tree and a type that stops colliding lose theirs.
void test_collision_follows_bodies(rtti::context& ctx)
{
    const auto trunk_mesh = make_collision_mesh("collision_follow_tree", COLLISION_TRUNK);
    require(static_cast<bool>(trunk_mesh), "the collision test mesh is made");
    auto& am = ctx.get_cached<asset_manager>();
    auto tree = std::make_shared<foliage_type>();
    tree->mesh_asset = trunk_mesh;
    tree->collision = foliage_collision::trunk;
    const std::string type_key = "engine:/embedded/foliage_test/collision_tree.foliage";
    am.unload_asset<foliage_type>(type_key);
    const auto tree_type = am.get_asset_from_instance<foliage_type>(type_key, tree);
    auto store = std::make_shared<foliage_store>();
    std::vector<foliage_placement> plants = {make_plant(math::vec3(2.0f, 0.0f, 0.0f)), make_plant(math::vec3(70.0f, 0.0f, 0.0f))};
    store->add(plants);
    const std::string store_key = "engine:/embedded/foliage_test/collision.finst";
    am.unload_asset<foliage_store>(store_key);
    const auto store_handle = am.get_asset_from_instance<foliage_store>(store_key, store);

    auto& scn = ctx.get_cached<ecs>().get_scene();
    auto& registry = *scn.registry;
    auto backend = create_physics_backend();
    backend->init();
    const math::vec3 origin(-3000.0f, 0.0f, 3000.0f);
    auto forest = scene::create_entity(registry, "forest");
    forest.get<transform_component>().set_position_global(origin);
    (void)forest.get_or_emplace<active_component>();
    auto& component = forest.emplace<foliage_component>();
    component.set_types({tree_type});
    component.set_store(store_handle);
    auto ball = scene::create_entity(registry, "ball");
    ball.get<transform_component>().set_position_global(origin + math::vec3(0.0f, 0.5f, 0.0f));
    (void)ball.get_or_emplace<active_component>();
    auto& body = ball.emplace<physics_component>();
    body.set_body_type(rigidbody_type::dynamic);
    body.set_is_using_gravity(false);
    physics_compound_shape compound;
    physics_sphere_shape sphere;
    sphere.radius = 0.5f;
    compound.shape = sphere;
    body.set_shapes({compound});
    backend->on_play_begin(ctx);
    const delta_t dt(1.0f / 60.0f);
    foliage_colliders colliders;
    const auto update = [&]()
    {
        colliders.update(scn, *backend, 1.0f, dt.count());
        backend->sync_to_physics(ctx, dt);
        backend->simulate(dt);
        backend->sync_from_physics(ctx);
        backend->dispatch_contacts(ctx);
    };
    const math::vec3 along_z(0.0f, 0.0f, 1.0f);
    const auto hits_tree = [&](float x)
    {
        return cast_test_ray(*backend, origin + math::vec3(x, 1.0f, -10.0f), along_z).first == forest.entity();
    };

    update();
    check(hits_tree(2.0f) && !hits_tree(70.0f), "the tree beside the ball collides and the far one does not");
    forest.get<transform_component>().set_position_global(origin + math::vec3(1.0f, 0.0f, 0.0f));
    update();
    check(hits_tree(3.0f) && !hits_tree(2.0f), "a moved forest's colliders move with it");
    forest.get<transform_component>().set_position_global(origin);
    update();
    ball.get<transform_component>().set_position_global(origin + math::vec3(70.0f, 0.5f, 4.0f));
    update();
    check(!hits_tree(2.0f) && hits_tree(70.0f), "the ball moved away takes the colliders along");

    component.plants_collide = false;
    update();
    check(!hits_tree(70.0f), "a Foliage component with Plants Collide off makes none of its plants collide");
    component.plants_collide = true;
    update();
    check(hits_tree(70.0f), "a Foliage component with Plants Collide on again collides again");

    const uint32_t far_id = store->decode_cell(get_test_cell(*store, 2, 0)).front().id;
    component.hide_instance(far_id);
    update();
    check(!hits_tree(70.0f), "a felled tree loses its collider");
    component.show_instance(far_id);
    update();
    check(hits_tree(70.0f), "a tree shown again collides again");
    // Shown again in the update the ball leaves it: the tree gets no collider, and keeps none once hidden again.
    component.hide_instance(far_id);
    update();
    component.show_instance(far_id);
    ball.get<transform_component>().set_position_global(origin + math::vec3(2.0f, 0.5f, 4.0f));
    update();
    component.hide_instance(far_id);
    update();
    component.show_instance(far_id);
    update();
    check(hits_tree(2.0f) && !hits_tree(70.0f), "a tree shown again as the ball leaves it gets no collider");
    ball.get<transform_component>().set_position_global(origin + math::vec3(70.0f, 0.5f, 4.0f));
    update();
    tree->collision = foliage_collision::none;
    update();
    check(!hits_tree(70.0f), "a type that stops colliding loses its colliders");

    // A ball 9 m from the near tree, past the margin: at rest it makes the tree collide only when asleep beside it, and
    // flying at it the tree collides ahead of it.
    tree->collision = foliage_collision::trunk;
    ball.get<transform_component>().set_position_global(origin + math::vec3(11.0f, 0.5f, 0.0f));
    body.set_velocity_internal(math::vec3(0.0f));
    colliders.update(scn, *backend, 1.0f, dt.count());
    check(!hits_tree(2.0f), "a ball at rest past the margin makes the tree not collide");
    body.set_velocity_internal(math::vec3(-100.0f, 0.0f, 0.0f));
    colliders.update(scn, *backend, 1.0f, dt.count());
    check(hits_tree(2.0f), "a ball flying at the tree makes it collide before it is within the margin");
    // Asleep 5 m from the tree, past what a smaller margin would keep, the ball keeps it colliding.
    tree->collision = foliage_collision::none;
    colliders.update(scn, *backend, 1.0f, dt.count());
    tree->collision = foliage_collision::trunk;
    ball.get<transform_component>().set_position_global(origin + math::vec3(7.5f, 0.5f, 0.0f));
    body.set_velocity_internal(math::vec3(0.0f));
    body.set_sleeping_internal(true);
    colliders.update(scn, *backend, 1.0f, dt.count());
    check(hits_tree(2.0f), "a sleeping ball makes the plants within the margin collide");

    backend->on_play_end(ctx);
    scene::destroy_entity(ball);
    scene::destroy_entity(forest);
    backend->deinit();
}

void run_foliage_suite(rtti::context& ctx)
{
    RUN_CASE(test_instance_encoding());
    RUN_CASE(test_store_round_trip());
    RUN_CASE(test_type_file());
    RUN_CASE(test_edits_touch_only_their_cells());
    RUN_CASE(test_revisions_name_content());
    RUN_CASE(test_impostor_frames());
    RUN_CASE(test_impostor_roughness_spread());
    RUN_CASE(test_edits_keep_other_plants_bytes());
    RUN_CASE(test_gpu_layout());
    RUN_CASE(test_lod_choice());
    RUN_CASE(test_select_type_bounds());
    RUN_CASE(test_foliage_shading_packing());
    RUN_CASE(test_view_selection());
    RUN_CASE(test_offset_margin());
    RUN_CASE(test_thinning());
    RUN_CASE(test_thinned_out_store());
    RUN_CASE(test_erased_generated());
    RUN_CASE(test_generated_id_collisions());
    RUN_CASE(test_generated_key());
    RUN_CASE(test_distance_thinning());
    RUN_CASE(test_shadow_selection());
    RUN_CASE(test_gpu_cull_plan());
    RUN_CASE(test_gpu_cull_plan_bounds());
    RUN_CASE(test_gpu_shadow_cull_plan());
    RUN_CASE(test_gpu_cull_keys_and_cells());
    RUN_CASE(test_gpu_cull_constants_mirror());
    RUN_CASE(test_gpu_cull_two_pass_layout());
    RUN_CASE(test_occlusion_pyramid_coverage());
    RUN_CASE(test_occlusion_sphere_bounds());
    RUN_CASE(test_occlusion_box_bounds());
    RUN_CASE(test_scatter_sources(ctx));
    RUN_CASE(test_ground_sink());
    RUN_CASE(test_scatter_cells());
    RUN_CASE(test_scatter_ring(ctx));
    RUN_CASE(test_scatter_ring_thinning(ctx));
    RUN_CASE(test_query());
    RUN_CASE(test_ray_query());
    RUN_CASE(test_plant_drawn());
    RUN_CASE(test_moved_and_regenerated());
    RUN_CASE(test_plant_matrix());
    RUN_CASE(test_wind());
    RUN_CASE(test_interaction());
    RUN_CASE(test_interaction_bodies(ctx));
    RUN_CASE(test_wind_round_trips());
    RUN_CASE(test_base_shade());
    RUN_CASE(test_canopy_occlusion());
    RUN_CASE(test_gi_canopy());
    RUN_CASE(test_gi_canopy_shader_math());
    RUN_CASE(test_far_canopy());
    RUN_CASE(test_collision_plants());
    RUN_CASE(test_auto_plants());
    RUN_CASE(test_collision_colliders());
    RUN_CASE(test_collision_in_play(ctx));
    RUN_CASE(test_nav_bounds_hold_plants(ctx));
    RUN_CASE(test_collision_follows_bodies(ctx));
    RUN_CASE(test_far_impostor_shaders());
}

} // namespace

REGISTER_TEST_SUITE("foliage", run_foliage_suite)
