/*
 * Validation suite for generated mesh LODs (mesh::generate_lods_for_load_data).
 *
 * Runs inside the unravel-tests runner:
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite "mesh lods"
 *
 * What it pins:
 *   - a level drops separate pieces far below its error (debris), with the open edges it keeps locked;
 *   - a level that stalls on vertices its attribute seams lock (a mesh split at every vertex) is simplified again
 *     across the seams;
 *   - without Preserve Area a canopy of leaf cards (every vertex on an open edge) keeps every card, since dropping
 *     them would empty it;
 *   - with Preserve Area each level halves the cards and grows the ones that stay to keep the canopy's area, with
 *     indices that reach the copied vertices, the same every time;
 *   - a level of pieces of mixed sizes passes over a piece that does not fit what is left of its budget for the
 *     smaller ones after it, so it lands at its budget;
 *   - mesh::find_card_submeshes tells the submesh of leaf cards from the trunk.
 */

#include "../tests.h"

#include <engine/rendering/mesh.h>

#include <array>
#include <cmath>
#include <cstring>
#include <random>
#include <string>
#include <vector>

using namespace unravel;
using namespace unravel::test;

namespace
{

/// Faces in the needle submesh of make_tree_load_data.
constexpr uint32_t TREE_CARD_COUNT = 2000;

void pack_tree_vertex(mesh::load_data& data, uint32_t vertex, const math::vec3& position, const math::vec3& normal,
                      float u, float v)
{
    const float packed_position[4] = {position.x, position.y, position.z, 0.0f};
    const float packed_normal[4] = {normal.x, normal.y, normal.z, 0.0f};
    const float packed_uv[4] = {u, v, 0.0f, 0.0f};
    bgfx::vertexPack(packed_position, false, bgfx::Attrib::Position, data.vertex_format, data.vertex_data.data(), vertex);
    bgfx::vertexPack(packed_normal, false, bgfx::Attrib::Normal, data.vertex_format, data.vertex_data.data(), vertex);
    bgfx::vertexPack(packed_uv, false, bgfx::Attrib::TexCoord0, data.vertex_format, data.vertex_data.data(), vertex);
    data.bbox.add_point(position);
}

/// A tree the way plant models are built: an open trunk tube, and a canopy of separate leaf cards (two triangles,
/// four vertices each, every vertex on an open edge) around it.
auto make_tree_load_data() -> mesh::load_data
{
    mesh::load_data data;
    data.vertex_format.begin(bgfx::RendererType::Noop)
        .add(bgfx::Attrib::Position, 3, bgfx::AttribType::Float)
        .add(bgfx::Attrib::Normal, 3, bgfx::AttribType::Float)
        .add(bgfx::Attrib::TexCoord0, 2, bgfx::AttribType::Float)
        .end();
    constexpr uint32_t sides = 16;
    constexpr uint32_t rings = 33;
    const uint32_t trunk_vertices = sides * rings;
    data.vertex_count = trunk_vertices + TREE_CARD_COUNT * 4;
    data.vertex_data.assign(size_t(data.vertex_count) * data.vertex_format.getStride(), 0u);
    data.bbox.reset();

    auto add_face = [&](uint32_t group, uint32_t a, uint32_t b, uint32_t c)
    {
        auto& face = data.triangle_data.emplace_back();
        face.data_group_id = group;
        face.indices[0] = a;
        face.indices[1] = b;
        face.indices[2] = c;
    };

    for(uint32_t ring = 0; ring < rings; ++ring)
    {
        for(uint32_t side = 0; side < sides; ++side)
        {
            const float angle = float(side) / float(sides) * 6.2831853f;
            const math::vec3 normal(std::cos(angle), 0.0f, std::sin(angle));
            pack_tree_vertex(data, ring * sides + side, normal * 0.3f + math::vec3(0.0f, float(ring) * 0.25f, 0.0f),
                             normal, float(side) / float(sides), float(ring) / float(rings));
        }
    }
    auto& trunk = data.submeshes.emplace_back();
    trunk.data_group_id = 0;
    trunk.vertex_start = 0;
    trunk.vertex_count = trunk_vertices;
    trunk.face_start = 0;
    for(uint32_t ring = 0; ring + 1 < rings; ++ring)
    {
        for(uint32_t side = 0; side < sides; ++side)
        {
            const uint32_t a = ring * sides + side;
            const uint32_t b = ring * sides + (side + 1) % sides;
            add_face(0, a, a + sides, b);
            add_face(0, b, a + sides, b + sides);
        }
    }
    trunk.face_count = uint32_t(data.triangle_data.size());

    std::mt19937 random(7);
    std::uniform_real_distribution<float> unit(-1.0f, 1.0f);
    auto& needles = data.submeshes.emplace_back();
    needles.data_group_id = 1;
    needles.vertex_start = int32_t(trunk_vertices);
    needles.vertex_count = TREE_CARD_COUNT * 4;
    needles.face_start = int32_t(data.triangle_data.size());
    for(uint32_t card = 0; card < TREE_CARD_COUNT; ++card)
    {
        math::vec3 centre(unit(random), unit(random), unit(random));
        centre = centre * 3.0f + math::vec3(0.0f, 5.0f, 0.0f);
        const math::vec3 normal = math::normalize(math::vec3(unit(random), unit(random) + 2.5f, unit(random)));
        const math::vec3 across = math::normalize(math::cross(normal, math::vec3(1.0f, 0.0f, 0.0f))) * 0.1f;
        const math::vec3 along = math::cross(normal, across);
        const uint32_t first = trunk_vertices + card * 4;
        pack_tree_vertex(data, first + 0, centre - across - along, normal, 0.0f, 0.0f);
        pack_tree_vertex(data, first + 1, centre + across - along, normal, 1.0f, 0.0f);
        pack_tree_vertex(data, first + 2, centre + across + along, normal, 1.0f, 1.0f);
        pack_tree_vertex(data, first + 3, centre - across + along, normal, 0.0f, 1.0f);
        add_face(1, first + 0, first + 1, first + 2);
        add_face(1, first + 0, first + 2, first + 3);
    }
    needles.face_count = TREE_CARD_COUNT * 2;
    data.triangle_count = uint32_t(data.triangle_data.size());
    return data;
}

auto read_tree_position(const mesh::load_data& data, uint32_t vertex) -> math::vec3
{
    float position[4];
    bgfx::vertexUnpack(position, bgfx::Attrib::Position, data.vertex_format, data.vertex_data.data(), vertex);
    return {position[0], position[1], position[2]};
}

/// Surface area of one submesh of a generated level.
auto get_tree_lod_area(const mesh::load_data& data, const mesh::lod_load_data& lod, size_t submesh) -> float
{
    const auto& range = lod.submeshes[submesh];
    float area = 0.0f;
    for(uint32_t face = 0; face < range.face_count; ++face)
    {
        const size_t first = (size_t(range.face_start) + face) * 3;
        const math::vec3 a = read_tree_position(data, lod.index_data[first]);
        const math::vec3 b = read_tree_position(data, lod.index_data[first + 1]);
        const math::vec3 c = read_tree_position(data, lod.index_data[first + 2]);
        area += 0.5f * math::length(math::cross(b - a, c - a));
    }
    return area;
}

void test_preserve_area()
{
    // Without Preserve Area LODs keep open edges where they are, and dropping the cards would empty the canopy, so a
    // canopy of leaf cards (every vertex on an open edge) keeps every card.
    auto plain = make_tree_load_data();
    mesh::generate_lods_for_load_data(plain, mesh::generate_default_lod_configs(plain, 0.01f));
    check(!plain.lods.empty(), "the trunk reduces, so the plain tree has LODs");
    bool keeps_cards = !plain.lods.empty();
    for(const auto& lod : plain.lods)
    {
        keeps_cards = keeps_cards && lod.submeshes[1].face_count == TREE_CARD_COUNT * 2;
    }
    check(keeps_cards, "without Preserve Area every level keeps every leaf card");
    check(!plain.detail_bbox.is_populated(), "levels that grow nothing leave the full-detail box to the mesh's box");

    auto tree = make_tree_load_data();
    const uint32_t vertex_count = tree.vertex_count;
    const math::bbox full_detail = tree.bbox;
    const float card_area = 0.2f * 0.2f * float(TREE_CARD_COUNT);
    const auto configs = mesh::generate_default_lod_configs(tree, 0.01f);
    lod_options options;
    options.preserve_area = true;
    check(mesh::generate_lods_for_load_data(tree, configs, options), "Preserve Area LODs generate");
    check(tree.lods.size() == configs.size(), "a plant gets every level it asks for");
    check(tree.vertex_count > vertex_count, "the grown cards are copies after the mesh's own vertices");
    check_eq(tree.vertex_data.size(), size_t(tree.vertex_count) * tree.vertex_format.getStride(),
             "the vertex data holds the copies");
    bool are_indices_valid = true;
    for(const auto& lod : tree.lods)
    {
        for(const uint32_t index : lod.index_data)
        {
            are_indices_valid = are_indices_valid && index < tree.vertex_count;
        }
    }
    check(are_indices_valid, "every level's indices reach the vertex data");
    bool are_copies_bounded = true;
    for(uint32_t v = vertex_count; v < tree.vertex_count; ++v)
    {
        are_copies_bounded = are_copies_bounded && tree.bbox.contains_point(read_tree_position(tree, v), 1e-4f);
    }
    check(are_copies_bounded, "the mesh's bounds hold the grown cards");
    // The full-detail level keeps its own box: sizes on screen and heights measure the plant as drawn up close.
    check(tree.detail_bbox.min == full_detail.min && tree.detail_bbox.max == full_detail.max,
          "the full-detail box is the mesh's box before the grown cards");
    check(tree.bbox.contains_point(tree.detail_bbox.min, 0.0f) && tree.bbox.contains_point(tree.detail_bbox.max, 0.0f),
          "the box of every level holds the full-detail box");
    check(math::length(tree.bbox.get_extents()) > math::length(tree.detail_bbox.get_extents()),
          "grown cards reach past the full-detail level");
    mesh grown;
    auto loaded = make_tree_load_data();
    mesh::generate_lods_for_load_data(loaded, configs, options);
    check(grown.load_mesh(std::move(loaded), false), "the grown tree loads");
    check(grown.get_detail_bounds().min == full_detail.min && grown.get_detail_bounds().max == full_detail.max,
          "a loaded mesh answers its full-detail box");
    check(grown.get_bounds().min == tree.bbox.min && grown.get_bounds().max == tree.bbox.max,
          "and keeps the box of every level for culling");
    // Load data made without its box: the full-detail box is its own vertices', not the grown cards'.
    auto unbounded = make_tree_load_data();
    unbounded.bbox.reset();
    mesh::generate_lods_for_load_data(unbounded, configs, options);
    check(unbounded.detail_bbox.min == full_detail.min && unbounded.detail_bbox.max == full_detail.max,
          "load data without a box measures its own vertices as the full-detail level");

    mesh plain_mesh;
    auto plain_loaded = make_tree_load_data();
    mesh::generate_lods_for_load_data(plain_loaded, mesh::generate_default_lod_configs(plain_loaded, 0.01f));
    check(plain_mesh.load_mesh(std::move(plain_loaded), false), "the plain tree loads");
    check(plain_mesh.get_detail_bounds().min == plain.bbox.min && plain_mesh.get_detail_bounds().max == plain.bbox.max,
          "a mesh without grown levels measures its own box");

    // Each level halves the cards and grows the kept ones to keep the canopy's area, up to the growth limit.
    uint32_t previous_cards = TREE_CARD_COUNT * 2;
    for(size_t level = 0; level < tree.lods.size() && level < 3; ++level)
    {
        const auto& lod = tree.lods[level];
        const uint32_t cards = lod.submeshes[1].face_count;
        const auto target = uint32_t(std::max(1.0f, float(configs[level].first) * (float(TREE_CARD_COUNT * 2) / float(tree.triangle_count))));
        const std::string name = "level " + std::to_string(level + 1);
        check(cards <= target && cards + 2 >= target, name + " keeps the cards its triangle budget holds");
        check(cards < previous_cards, name + " has fewer cards than the level before");
        check_near(get_tree_lod_area(tree, lod, 1) / card_area, 1.0f, 0.02f, name + " keeps the canopy's area");
        previous_cards = cards;
    }

    // The same mesh builds the same levels.
    auto again = make_tree_load_data();
    mesh::generate_lods_for_load_data(again, configs, options);
    bool is_same = again.lods.size() == tree.lods.size() && again.vertex_data == tree.vertex_data;
    for(size_t level = 0; is_same && level < tree.lods.size(); ++level)
    {
        is_same = again.lods[level].index_data == tree.lods[level].index_data;
    }
    check(is_same, "Preserve Area LODs are deterministic");

    const auto cards = mesh::find_card_submeshes(make_tree_load_data());
    check(cards == std::vector<bool>{false, true}, "the needles are a submesh of leaf cards and the trunk is not");
}

/// Strips in make_mixed_canopy_load_data, one in this many pieces.
constexpr uint32_t CANOPY_STRIP_EVERY = 8;
/// Quads along a strip: a strip is twice as many triangles.
constexpr uint32_t CANOPY_STRIP_QUADS = 15;

/// A canopy of separate pieces of mixed sizes: leaf cards of two triangles, and long strips of thirty.
auto make_mixed_canopy_load_data() -> mesh::load_data
{
    mesh::load_data data;
    data.vertex_format = make_tree_load_data().vertex_format;
    constexpr uint32_t piece_count = 800;
    std::mt19937 random(5);
    std::uniform_real_distribution<float> unit(-1.0f, 1.0f);
    data.bbox.reset();
    auto& submesh = data.submeshes.emplace_back();
    submesh.data_group_id = 0;
    submesh.vertex_start = 0;
    submesh.face_start = 0;
    for(uint32_t piece = 0; piece < piece_count; ++piece)
    {
        const bool is_strip = piece % CANOPY_STRIP_EVERY == 0;
        const uint32_t quads = is_strip ? CANOPY_STRIP_QUADS : 1;
        const math::vec3 centre = math::vec3(unit(random), unit(random), unit(random)) * 3.0f + math::vec3(0.0f, 5.0f, 0.0f);
        const uint32_t first = data.vertex_count;
        data.vertex_count += (quads + 1) * 2;
        data.vertex_data.resize(size_t(data.vertex_count) * data.vertex_format.getStride(), 0u);
        for(uint32_t step = 0; step <= quads; ++step)
        {
            const float along = float(step) * 0.2f;
            const float v = float(step) / float(quads);
            pack_tree_vertex(data, first + step * 2, centre + math::vec3(along, 0.0f, -0.1f), math::vec3(0.0f, 1.0f, 0.0f), 0.0f, v);
            pack_tree_vertex(data, first + step * 2 + 1, centre + math::vec3(along, 0.0f, 0.1f), math::vec3(0.0f, 1.0f, 0.0f), 1.0f, v);
        }
        for(uint32_t quad = 0; quad < quads; ++quad)
        {
            const uint32_t a = first + quad * 2;
            for(const auto& corners : {std::array<uint32_t, 3>{a, a + 1, a + 2}, std::array<uint32_t, 3>{a + 1, a + 3, a + 2}})
            {
                auto& face = data.triangle_data.emplace_back();
                face.data_group_id = 0;
                face.indices[0] = corners[0];
                face.indices[1] = corners[1];
                face.indices[2] = corners[2];
            }
        }
    }
    submesh.vertex_count = data.vertex_count;
    submesh.face_count = uint32_t(data.triangle_data.size());
    data.triangle_count = submesh.face_count;
    return data;
}

void test_mixed_pieces_fill_the_budget()
{
    // A strip early in a level's order may not fit what is left of its budget: the level passes over it for the
    // smaller cards after it, and lands at its budget instead of stopping short.
    auto canopy = make_mixed_canopy_load_data();
    const auto configs = mesh::generate_default_lod_configs(canopy, 0.01f);
    lod_options options;
    options.preserve_area = true;
    require(mesh::generate_lods_for_load_data(canopy, configs, options) && !canopy.lods.empty(), "the mixed canopy has LODs");
    for(size_t level = 0; level < canopy.lods.size() && level < 3; ++level)
    {
        const uint32_t faces = canopy.lods[level].face_count;
        const auto target = uint32_t(std::min(configs[level].first, size_t(canopy.triangle_count)));
        check(faces <= target && faces + 2 >= target,
              "level " + std::to_string(level + 1) + " keeps " + std::to_string(faces) + " of a budget of " +
                  std::to_string(target) + " faces");
    }
}

/// Specks in make_specked_trunk_load_data.
constexpr uint32_t SPECK_COUNT = 40;

/// The tree's trunk, with tiny separate triangles (specks of debris) around it in the same submesh.
auto make_specked_trunk_load_data(uint32_t& first_speck_vertex) -> mesh::load_data
{
    auto tree = make_tree_load_data();
    mesh::load_data data;
    data.vertex_format = tree.vertex_format;
    const auto& trunk = tree.submeshes[0];
    first_speck_vertex = trunk.vertex_count;
    data.vertex_count = trunk.vertex_count + SPECK_COUNT * 3;
    data.vertex_data.assign(size_t(data.vertex_count) * data.vertex_format.getStride(), 0u);
    std::memcpy(data.vertex_data.data(), tree.vertex_data.data(), size_t(trunk.vertex_count) * data.vertex_format.getStride());
    data.bbox = tree.bbox;
    data.triangle_data.assign(tree.triangle_data.begin(), tree.triangle_data.begin() + trunk.face_count);
    std::mt19937 random(11);
    std::uniform_real_distribution<float> unit(-1.0f, 1.0f);
    for(uint32_t speck = 0; speck < SPECK_COUNT; ++speck)
    {
        const math::vec3 centre(unit(random) * 2.0f, 4.0f + unit(random) * 3.0f, unit(random) * 2.0f);
        const math::vec3 normal(0.0f, 1.0f, 0.0f);
        const uint32_t first = first_speck_vertex + speck * 3;
        pack_tree_vertex(data, first + 0, centre + math::vec3(-0.01f, 0.0f, -0.01f), normal, 0.0f, 0.0f);
        pack_tree_vertex(data, first + 1, centre + math::vec3(0.01f, 0.0f, -0.01f), normal, 1.0f, 0.0f);
        pack_tree_vertex(data, first + 2, centre + math::vec3(0.0f, 0.0f, 0.01f), normal, 0.5f, 1.0f);
        auto& face = data.triangle_data.emplace_back();
        face.data_group_id = 0;
        face.indices[0] = first;
        face.indices[1] = first + 2;
        face.indices[2] = first + 1;
    }
    auto& submesh = data.submeshes.emplace_back(trunk);
    submesh.vertex_count = data.vertex_count;
    submesh.face_count = uint32_t(data.triangle_data.size());
    data.triangle_count = submesh.face_count;
    return data;
}

void test_small_pieces_drop()
{
    // Debris far below a level's error goes, open edges or not; the trunk it sits around stays.
    uint32_t first_speck_vertex = 0;
    auto data = make_specked_trunk_load_data(first_speck_vertex);
    mesh::generate_lods_for_load_data(data, mesh::generate_default_lod_configs(data, 0.01f));
    require(!data.lods.empty(), "the specked trunk has LODs");
    const auto& last = data.lods.back();
    bool has_speck = false;
    for(const uint32_t index : last.index_data)
    {
        has_speck = has_speck || index >= first_speck_vertex;
    }
    check(!has_speck, "the coarsest level drops the specks");
    check(last.face_count > 0 && last.face_count < data.triangle_count, "the coarsest level keeps a reduced trunk");
}

/// A sphere split the way scans often are: every triangle has its own three vertices, so every position is a seam
/// between several copies of its vertex.
auto make_split_sphere_load_data() -> mesh::load_data
{
    mesh::load_data data;
    data.vertex_format.begin(bgfx::RendererType::Noop)
        .add(bgfx::Attrib::Position, 3, bgfx::AttribType::Float)
        .add(bgfx::Attrib::Normal, 3, bgfx::AttribType::Float)
        .add(bgfx::Attrib::TexCoord0, 2, bgfx::AttribType::Float)
        .end();
    constexpr uint32_t rings = 24;
    constexpr uint32_t sides = 48;
    auto point = [](uint32_t ring, uint32_t side)
    {
        const float polar = float(ring) / float(rings) * 3.14159265f;
        const float azimuth = float(side) / float(sides) * 6.2831853f;
        return math::vec3(std::sin(polar) * std::cos(azimuth), std::cos(polar), std::sin(polar) * std::sin(azimuth));
    };
    std::vector<std::array<std::pair<uint32_t, uint32_t>, 3>> faces;
    for(uint32_t ring = 0; ring < rings; ++ring)
    {
        for(uint32_t side = 0; side < sides; ++side)
        {
            const uint32_t next = side + 1;
            if(ring > 0)
            {
                faces.push_back({{{ring, side}, {ring, next}, {ring + 1, side}}});
            }
            if(ring + 1 < rings)
            {
                faces.push_back({{{ring, next}, {ring + 1, next}, {ring + 1, side}}});
            }
        }
    }
    data.vertex_count = uint32_t(faces.size() * 3);
    data.vertex_data.assign(size_t(data.vertex_count) * data.vertex_format.getStride(), 0u);
    data.bbox.reset();
    auto& submesh = data.submeshes.emplace_back();
    submesh.data_group_id = 0;
    submesh.vertex_start = 0;
    submesh.vertex_count = data.vertex_count;
    submesh.face_start = 0;
    for(size_t f = 0; f < faces.size(); ++f)
    {
        auto& face = data.triangle_data.emplace_back();
        face.data_group_id = 0;
        for(uint32_t k = 0; k < 3; ++k)
        {
            const auto [ring, side] = faces[f][k];
            const math::vec3 position = point(ring, side % sides);
            const auto vertex = uint32_t(f * 3 + k);
            pack_tree_vertex(data, vertex, position, position, float(side) / float(sides), float(ring) / float(rings));
            face.indices[k] = vertex;
        }
    }
    submesh.face_count = uint32_t(data.triangle_data.size());
    data.triangle_count = submesh.face_count;
    return data;
}

void test_seams_everywhere()
{
    // Every vertex has several copies at its position, which locks it for collapses that keep seams. The level that
    // stalls is simplified again across the seams, which these copies' matching attributes make free.
    auto data = make_split_sphere_load_data();
    const auto configs = mesh::generate_default_lod_configs(data, 0.01f);
    mesh::generate_lods_for_load_data(data, configs);
    require(!data.lods.empty(), "a mesh split at every vertex gets LODs");
    check(data.lods[0].face_count <= data.triangle_count * 6 / 10,
          "its first level comes near half the triangles: " + std::to_string(data.lods[0].face_count) + " of " +
              std::to_string(data.triangle_count));
}

void run_mesh_lods_suite(rtti::context& /*ctx*/)
{
    RUN_CASE(test_small_pieces_drop());
    RUN_CASE(test_seams_everywhere());
    RUN_CASE(test_preserve_area());
    RUN_CASE(test_mixed_pieces_fill_the_budget());
}

} // namespace

REGISTER_TEST_SUITE("mesh lods", run_mesh_lods_suite)
