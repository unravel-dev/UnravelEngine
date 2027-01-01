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
 *   - mesh::find_card_submeshes tells the submesh of leaf cards from the trunk;
 *   - get_foliage_type_branches reads where a plant's branches reach out from: its trunk's axis and radius from the
 *     canopy's bake, its origin without a trunk;
 *   - mesh::bake_canopy finds the box the leaf cards fill in the mesh's root space (the whole mesh's without cards) and
 *     the cards' area there (none without cards), bends their normals and tangent frames toward its ellipsoid's and
 *     leaves the trunk, and a mesh with morph targets, alone;
 *   - the trunk it finds is the box of the tube under the leaf cards, the tube's radius across, from its foot up to half
 *     the plant's height (or where high cards start), where a node places it, in metres from centimetres under a
 *     scaling node, kept by a loaded mesh; a mesh without cards stands on its lower half;
 *     its hull points are a few of the vertices that reach farthest;
 *   - the sizes on screen at which levels take over: the default ones, a model's own, that they stay in order, that a
 *     mesh imported again with more levels draws them, and that a scene keeps them;
 *   - a level whose error covers less than a pixel takes over sooner than its default size, at one where its surface
 *     does lie that close, for every way a level is picked; a flat mesh takes its coarsest level as soon as one may;
 *     the errors of leaf cards that were dropped take none over sooner, nor does a surface that bones, a material or
 *     the wind bends.
 */

#include "../tests.h"
#include "scene_asset_fixture.h"
#include "soup_distance.h"

#include <engine/foliage/foliage_renderer.h>
#include <engine/meta/rendering/mesh.hpp>
#include <engine/meta/rendering/model.hpp>
#include <engine/rendering/camera.h>
#include <engine/rendering/lod_screen_sizes.h>
#include <engine/rendering/lod_shape_error.h>
#include <engine/rendering/material_graph/graph_material.h>
#include <engine/rendering/mesh.h>
#include <engine/rendering/model.h>
#include <engine/rendering/morph_targets.h>
#include <serialization/associative_archive.h>
#include <serialization/binary_archive.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <set>
#include <random>
#include <sstream>
#include <string>
#include <vector>

using namespace unravel;
using namespace unravel::test;

namespace
{

/// Faces in the needle submesh of make_tree_load_data.
constexpr uint32_t TREE_CARD_COUNT = 2000;
/// Vertices of the trunk of make_tree_load_data, which come first: sides times rings.
constexpr uint32_t TREE_TRUNK_VERTICES = 16 * 33;

void pack_tree_vertex(mesh::load_data& data, uint32_t vertex, const math::vec3& position, const math::vec3& normal,
                      float u, float v, const math::vec3& tangent = math::vec3(1.0f, 0.0f, 0.0f),
                      const math::vec3& bitangent = math::vec3(0.0f, 1.0f, 0.0f))
{
    const float packed_position[4] = {position.x, position.y, position.z, 0.0f};
    const float packed_normal[4] = {normal.x, normal.y, normal.z, 0.0f};
    const float packed_uv[4] = {u, v, 0.0f, 0.0f};
    const float packed_tangent[4] = {tangent.x, tangent.y, tangent.z, 0.0f};
    const float packed_bitangent[4] = {bitangent.x, bitangent.y, bitangent.z, 0.0f};
    bgfx::vertexPack(packed_position, false, bgfx::Attrib::Position, data.vertex_format, data.vertex_data.data(), vertex);
    bgfx::vertexPack(packed_normal, false, bgfx::Attrib::Normal, data.vertex_format, data.vertex_data.data(), vertex);
    bgfx::vertexPack(packed_uv, false, bgfx::Attrib::TexCoord0, data.vertex_format, data.vertex_data.data(), vertex);
    if(data.vertex_format.has(bgfx::Attrib::Tangent))
    {
        bgfx::vertexPack(packed_tangent, false, bgfx::Attrib::Tangent, data.vertex_format, data.vertex_data.data(), vertex);
        bgfx::vertexPack(packed_bitangent, false, bgfx::Attrib::Bitangent, data.vertex_format, data.vertex_data.data(), vertex);
    }
    data.bbox.add_point(position);
}

/// A tree the way plant models are built: an open trunk tube, and a canopy of separate leaf cards (two triangles,
/// four vertices each, every vertex on an open edge) around it. With @p with_frames its vertices carry tangents and
/// bitangents, a card's along its two sides.
auto make_tree_load_data(bool with_frames = false) -> mesh::load_data
{
    mesh::load_data data;
    data.vertex_format.begin(bgfx::RendererType::Noop)
        .add(bgfx::Attrib::Position, 3, bgfx::AttribType::Float)
        .add(bgfx::Attrib::Normal, 3, bgfx::AttribType::Float)
        .add(bgfx::Attrib::TexCoord0, 2, bgfx::AttribType::Float);
    if(with_frames)
    {
        data.vertex_format.add(bgfx::Attrib::Tangent, 3, bgfx::AttribType::Float)
            .add(bgfx::Attrib::Bitangent, 3, bgfx::AttribType::Float);
    }
    data.vertex_format.end();
    constexpr uint32_t sides = 16;
    constexpr uint32_t rings = 33;
    const uint32_t trunk_vertices = sides * rings;
    static_assert(sides * rings == TREE_TRUNK_VERTICES, "the trunk's vertices come first");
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
        const math::vec3 tangent = math::normalize(across);
        const math::vec3 bitangent = math::normalize(along);
        pack_tree_vertex(data, first + 0, centre - across - along, normal, 0.0f, 0.0f, tangent, bitangent);
        pack_tree_vertex(data, first + 1, centre + across - along, normal, 1.0f, 0.0f, tangent, bitangent);
        pack_tree_vertex(data, first + 2, centre + across + along, normal, 1.0f, 1.0f, tangent, bitangent);
        pack_tree_vertex(data, first + 3, centre - across + along, normal, 0.0f, 1.0f, tangent, bitangent);
        add_face(1, first + 0, first + 1, first + 2);
        add_face(1, first + 0, first + 2, first + 3);
    }
    needles.face_count = TREE_CARD_COUNT * 2;
    data.triangle_count = uint32_t(data.triangle_data.size());
    return data;
}

auto read_tree_attribute(const mesh::load_data& data, bgfx::Attrib::Enum attrib, uint32_t vertex) -> math::vec3
{
    float value[4];
    bgfx::vertexUnpack(value, attrib, data.vertex_format, data.vertex_data.data(), vertex);
    return {value[0], value[1], value[2]};
}

auto read_tree_position(const mesh::load_data& data, uint32_t vertex) -> math::vec3
{
    return read_tree_attribute(data, bgfx::Attrib::Position, vertex);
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

/// The normal of the ellipsoid inscribed in @p canopy at @p point: the gradient of its equation.
auto get_test_canopy_outward(const math::bbox& canopy, const math::vec3& point) -> math::vec3
{
    const math::vec3 inverse_radii = mesh::get_canopy_inverse_radii(canopy);
    return math::normalize((point - canopy.get_center()) * inverse_radii * inverse_radii);
}

auto is_near(const math::vec3& lhs, const math::vec3& rhs, float tolerance) -> bool
{
    return math::length(lhs - rhs) <= tolerance;
}

/// Whether the leaf card vertices of @p bent carry the normal of the canopy's ellipsoid projected on the line of the
/// card's normal (@p reference holds the cards' own), mixed with the ellipsoid's by @p strength, and a tangent frame
/// square to it.
auto has_canopy_normals(const mesh::load_data& bent, const mesh::load_data& reference, float strength) -> bool
{
    for(uint32_t vertex = TREE_TRUNK_VERTICES; vertex < bent.vertex_count; ++vertex)
    {
        const math::vec3 outward = get_test_canopy_outward(bent.canopy_bbox, read_tree_position(bent, vertex));
        const math::vec3 own = math::normalize(read_tree_attribute(reference, bgfx::Attrib::Normal, vertex));
        const math::vec3 expected = math::normalize(own * (math::dot(own, outward) * (1.0f - strength)) + outward * strength);
        const math::vec3 normal = read_tree_attribute(bent, bgfx::Attrib::Normal, vertex);
        if(!is_near(normal, expected, 1e-4f))
        {
            return false;
        }
        if(!bent.vertex_format.has(bgfx::Attrib::Tangent))
        {
            continue;
        }
        const math::vec3 tangent = read_tree_attribute(bent, bgfx::Attrib::Tangent, vertex);
        const math::vec3 bitangent = read_tree_attribute(bent, bgfx::Attrib::Bitangent, vertex);
        const math::vec3 old_bitangent = read_tree_attribute(reference, bgfx::Attrib::Bitangent, vertex);
        const bool is_square = std::abs(math::length(tangent) - 1.0f) < 1e-4f && std::abs(math::dot(tangent, normal)) < 1e-4f &&
                               is_near(math::abs(bitangent), math::abs(math::cross(normal, tangent)), 1e-4f);
        if(!is_square || math::dot(bitangent, old_bitangent) < 0.0f)
        {
            return false;
        }
    }
    return true;
}

/// Whether the trunk's vertices (the first TREE_TRUNK_VERTICES) of @p lhs and @p rhs are the same bytes.
auto is_same_trunk(const mesh::load_data& lhs, const mesh::load_data& rhs) -> bool
{
    const size_t bytes = size_t(TREE_TRUNK_VERTICES) * lhs.vertex_format.getStride();
    return lhs.vertex_data.size() >= bytes && rhs.vertex_data.size() >= bytes &&
           std::memcmp(lhs.vertex_data.data(), rhs.vertex_data.data(), bytes) == 0;
}

/// The area of the faces of the submeshes @p cards marks in @p data, each corner placed by @p node.
auto get_test_card_area(const mesh::load_data& data, const std::vector<bool>& cards, const math::mat4& node) -> double
{
    double area = 0.0;
    for(size_t s = 0; s < data.submeshes.size(); ++s)
    {
        if(s >= cards.size() || !cards[s])
        {
            continue;
        }
        const auto& submesh = data.submeshes[s];
        for(uint32_t face = uint32_t(submesh.face_start); face < uint32_t(submesh.face_start) + submesh.face_count; ++face)
        {
            const auto& corners = data.triangle_data[face].indices;
            const auto at = [&](int corner) { return math::vec3(node * math::vec4(read_tree_position(data, corners[corner]), 1.0f)); };
            area += 0.5 * double(math::length(math::cross(at(1) - at(0), at(2) - at(0))));
        }
    }
    return area;
}

/// Where a plant's branches reach out from (get_foliage_type_branches), read from the trunk the canopy's bake finds.
void test_branch_reach()
{
    // The tube stands about the y axis with a radius of 0.3; the cards reach out to the box's widest side.
    auto tree = make_tree_load_data();
    mesh::bake_canopy(tree, mesh::find_card_submeshes(tree), 0.0f);
    const math::bbox box = tree.bbox;
    auto trunkless = make_tree_load_data();
    mesh::bake_canopy(trunkless, mesh::find_card_submeshes(trunkless), 0.0f);
    trunkless.trunk_bbox = math::bbox{};
    mesh loaded;
    require(loaded.load_mesh(std::move(tree), false), "the tree loads");
    const auto branches = get_foliage_type_branches(loaded);
    const float reach = std::max({-box.min.x, box.max.x, -box.min.z, box.max.z});
    check(std::abs(branches.x) < 1e-4f && std::abs(branches.y) < 1e-4f && std::abs(branches.z - 0.3f) < 1e-4f &&
              std::abs(branches.w - 1.0f / (reach - 0.3f)) < 1e-4f,
          "a tree's branches reach out from its trunk's side to the widest side of its box");
    // Without a trunk (a fern, a shrub as one mass) they reach out from where the plant stands, the mesh's origin.
    mesh fern;
    require(fern.load_mesh(std::move(trunkless), false), "the plant without a trunk loads");
    const auto fern_branches = get_foliage_type_branches(fern);
    check(fern_branches.x == 0.0f && fern_branches.y == 0.0f && fern_branches.z == 0.0f && std::abs(fern_branches.w - 1.0f / reach) < 1e-4f,
          "a plant without a trunk reaches out from its origin");
}

/// The trunk a canopy's bake finds: the tube under the leaf cards, in the root space; a mesh without cards stands on its
/// lower half.
void test_trunk()
{
    auto tree = make_tree_load_data();
    mesh::bake_canopy(tree, mesh::find_card_submeshes(tree), 0.0f);
    // The tube is 8 m tall and the cards start near 2 m: the trunk goes on inside them, up to half the plant's height.
    const float tree_top = 0.5f * std::max(tree.canopy_bbox.max.y, 8.0f);
    check(tree.trunk_bbox.is_populated() && is_near(tree.trunk_bbox.min, math::vec3(-0.3f, 0.0f, -0.3f), 1e-4f) &&
              is_near(tree.trunk_bbox.max, math::vec3(0.3f, tree_top, 0.3f), 1e-4f) && tree.canopy_bbox.min.y < tree_top,
          "a tree's trunk is its tube's box, the tube's radius across, from its foot up to half the plant's height inside a "
          "canopy that starts lower");

    // Cards that start above half the plant's height (a palm): the trunk reaches them.
    auto palm = make_tree_load_data();
    for(uint32_t vertex = TREE_TRUNK_VERTICES; vertex < palm.vertex_count; ++vertex)
    {
        const math::vec3 position = read_tree_position(palm, vertex) * math::vec3(1.0f, 0.25f, 1.0f) + math::vec3(0.0f, 6.5f, 0.0f);
        const float packed[4] = {position.x, position.y, position.z, 0.0f};
        bgfx::vertexPack(packed, false, bgfx::Attrib::Position, palm.vertex_format, palm.vertex_data.data(), vertex);
    }
    palm.bbox.reset();
    for(uint32_t vertex = 0; vertex < palm.vertex_count; ++vertex)
    {
        palm.bbox.add_point(read_tree_position(palm, vertex));
    }
    mesh::bake_canopy(palm, mesh::find_card_submeshes(palm), 0.0f);
    check(palm.canopy_bbox.min.y > 0.5f * palm.canopy_bbox.max.y && std::abs(palm.trunk_bbox.max.y - palm.canopy_bbox.min.y) < 1e-4f,
          "a trunk under cards that start above half the plant's height reaches up to them");

    // A quarter turn about the trunk and a stretch along y: the tube stands as it did, twice as tall.
    auto placed = make_tree_load_data();
    placed.root_node = std::make_unique<mesh::armature_node>();
    placed.root_node->submeshes = {0, 1};
    placed.root_node->local_transform.set_rotation(math::vec3(0.0f, 0.0f, -1.0f), math::vec3(0.0f, 1.0f, 0.0f), math::vec3(1.0f, 0.0f, 0.0f));
    placed.root_node->local_transform.set_scale(math::vec3(1.0f, 2.0f, 1.0f));
    mesh::bake_canopy(placed, mesh::find_card_submeshes(placed), 0.0f);
    check(is_near(placed.trunk_bbox.min, math::vec3(-0.3f, 0.0f, -0.3f), 1e-4f) &&
              is_near(placed.trunk_bbox.max, math::vec3(0.3f, 2.0f * tree_top, 0.3f), 1e-3f),
          "a trunk under a node is measured where the node places it");

    // In centimetres under a root node that scales them to metres: the same trunk, measured where the node places it.
    auto centimetres = make_tree_load_data();
    for(uint32_t vertex = 0; vertex < centimetres.vertex_count; ++vertex)
    {
        const math::vec3 position = read_tree_position(centimetres, vertex) * 100.0f;
        const float packed[4] = {position.x, position.y, position.z, 0.0f};
        bgfx::vertexPack(packed, false, bgfx::Attrib::Position, centimetres.vertex_format, centimetres.vertex_data.data(), vertex);
    }
    centimetres.bbox.min *= 100.0f;
    centimetres.bbox.max *= 100.0f;
    centimetres.root_node = std::make_unique<mesh::armature_node>();
    centimetres.root_node->submeshes = {0, 1};
    centimetres.root_node->local_transform.set_scale(math::vec3(0.01f));
    mesh::bake_canopy(centimetres, mesh::find_card_submeshes(centimetres), 0.0f);
    check(is_near(centimetres.trunk_bbox.min, tree.trunk_bbox.min, 1e-3f) && is_near(centimetres.trunk_bbox.max, tree.trunk_bbox.max, 1e-3f),
          "a trunk in centimetres under a node that scales it to metres is the same trunk");

    // Without cards the whole mesh is the canopy: a sphere's trunk stands in its lower half, narrower than the sphere.
    auto sphere = make_split_sphere_load_data();
    mesh::bake_canopy(sphere, mesh::find_card_submeshes(sphere), 0.0f);
    const auto& round = sphere.trunk_bbox;
    check(round.is_populated() && std::abs(round.min.y - sphere.bbox.min.y) < 1e-4f &&
              std::abs(round.max.y - (sphere.bbox.min.y + sphere.bbox.max.y) * 0.5f) < 1e-4f &&
              is_near(round.get_center() * math::vec3(1.0f, 0.0f, 1.0f), math::vec3(0.0f), 1e-3f) && round.get_extents().x > 0.3f &&
              round.get_extents().x < 0.9f,
          "a mesh without leaf cards stands on its lower half, narrower than it is");
    // The same sphere in centimetres under a node that scales it to metres stands on its lower half in metres.
    auto sphere_centimetres = make_split_sphere_load_data();
    for(uint32_t vertex = 0; vertex < sphere_centimetres.vertex_count; ++vertex)
    {
        const math::vec3 position = read_tree_position(sphere_centimetres, vertex) * 100.0f;
        const float packed[4] = {position.x, position.y, position.z, 0.0f};
        bgfx::vertexPack(packed, false, bgfx::Attrib::Position, sphere_centimetres.vertex_format, sphere_centimetres.vertex_data.data(), vertex);
    }
    sphere_centimetres.bbox.min *= 100.0f;
    sphere_centimetres.bbox.max *= 100.0f;
    sphere_centimetres.root_node = std::make_unique<mesh::armature_node>();
    for(uint32_t submesh = 0; submesh < uint32_t(sphere_centimetres.submeshes.size()); ++submesh)
    {
        sphere_centimetres.root_node->submeshes.push_back(submesh);
    }
    sphere_centimetres.root_node->local_transform.set_scale(math::vec3(0.01f));
    mesh::bake_canopy(sphere_centimetres, mesh::find_card_submeshes(sphere_centimetres), 0.0f);
    check(is_near(sphere_centimetres.trunk_bbox.min, round.min, 1e-3f) && is_near(sphere_centimetres.trunk_bbox.max, round.max, 1e-3f),
          "a mesh without leaf cards in centimetres stands on its lower half where its node places it");

    // The hull points are a few of the vertices, and in every direction they reach within a few hundredths of the
    // mesh's size of as far as the whole mesh does: a hull around them is the mesh's.
    const auto wraps = [](const mesh::load_data& data)
    {
        const auto& hull = data.hull_points;
        const float size = math::length(data.bbox.get_dimensions());
        std::mt19937 random(11);
        std::uniform_real_distribution<float> unit(-1.0f, 1.0f);
        bool reaches = hull.size() >= 4 && hull.size() <= 128;
        for(int sample = 0; sample < 64 && reaches; ++sample)
        {
            const math::vec3 direction = math::normalize(math::vec3(unit(random), unit(random), unit(random)) + math::vec3(0.0f, 0.0f, 1e-3f));
            float mesh_reach = std::numeric_limits<float>::lowest();
            for(uint32_t vertex = 0; vertex < data.vertex_count; ++vertex)
            {
                mesh_reach = std::max(mesh_reach, math::dot(read_tree_position(data, vertex), direction));
            }
            float hull_reach = std::numeric_limits<float>::lowest();
            for(const auto& point : hull)
            {
                hull_reach = std::max(hull_reach, math::dot(point, direction));
            }
            reaches = hull_reach <= mesh_reach + 1e-4f && hull_reach >= mesh_reach - 0.03f * size;
        }
        return reaches;
    };
    const bool on_sphere = std::all_of(sphere.hull_points.begin(),
                                       sphere.hull_points.end(),
                                       [](const math::vec3& point) { return std::abs(math::length(point) - 1.0f) < 1e-4f; });
    check(wraps(tree) && wraps(sphere) && on_sphere, "the hull points are a few of the vertices, as far reaching as the whole mesh");
    // A sphere pressed flat encloses no volume: it has no hull points.
    auto flat = make_split_sphere_load_data();
    for(uint32_t vertex = 0; vertex < flat.vertex_count; ++vertex)
    {
        const math::vec3 position = read_tree_position(flat, vertex) * math::vec3(1.0f, 0.0f, 1.0f);
        const float packed[4] = {position.x, position.y, position.z, 0.0f};
        bgfx::vertexPack(packed, false, bgfx::Attrib::Position, flat.vertex_format, flat.vertex_data.data(), vertex);
    }
    mesh::bake_canopy(flat, mesh::find_card_submeshes(flat), 0.0f);
    check(flat.hull_points.empty(), "a flat mesh has no hull points");

    mesh loaded;
    const math::bbox baked = tree.trunk_bbox;
    const auto hull = tree.hull_points;
    check(loaded.load_mesh(std::move(tree), false) && loaded.get_trunk_bounds().min == baked.min && loaded.get_trunk_bounds().max == baked.max &&
              loaded.get_hull_points() == hull,
          "a loaded mesh keeps its trunk and its hull points");

    // A far tree's impostor draws its trunk under the crown, from its foot up its trunk's box; a shadow map draws the
    // crown's quad alone, and so does a type without leaf cards, which the whole impostor shows.
    const auto impostor_trunk = get_foliage_impostor_trunk(loaded);
    check(impostor_trunk.axis.z == baked.get_extents().x && impostor_trunk.axis.w == baked.min.y && impostor_trunk.top == baked.max.y &&
              impostor_trunk.axis.x == baked.get_center().x && impostor_trunk.axis.y == baked.get_center().z,
          "a tree's impostor draws its trunk on the trunk's axis, from its foot to the top of its box");
    auto impostor_tree = make_tree_load_data();
    mesh::bake_canopy(impostor_tree, mesh::find_card_submeshes(impostor_tree), 0.0f);
    foliage_type_draw tree_type;
    tree_type.mesh_ptr = std::make_shared<mesh>();
    check(tree_type.mesh_ptr->load_mesh(std::move(impostor_tree), false) &&
              get_foliage_impostor_indices(tree_type, false) == FOLIAGE_IMPOSTOR_INDICES &&
              get_foliage_impostor_indices(tree_type, true) == FOLIAGE_IMPOSTOR_QUAD_INDICES,
          "a camera draws the tree's impostor with its trunk, a shadow map without");
    auto leafless = make_split_sphere_load_data();
    mesh::bake_canopy(leafless, mesh::find_card_submeshes(leafless), 0.0f);
    foliage_type_draw round_type;
    round_type.mesh_ptr = std::make_shared<mesh>();
    check(round_type.mesh_ptr->load_mesh(std::move(leafless), false) && get_foliage_impostor_trunk(*round_type.mesh_ptr).axis.z == 0.0f &&
              get_foliage_impostor_indices(round_type, false) == FOLIAGE_IMPOSTOR_QUAD_INDICES &&
              get_foliage_impostor_indices(foliage_type_draw{}, false) == FOLIAGE_IMPOSTOR_QUAD_INDICES,
          "a mesh without leaf cards, or none, draws no trunk");
}

void test_canopy()
{
    // The canopy is the box of the needles alone; at 0 nothing bends.
    auto plain = make_tree_load_data();
    math::bbox needles;
    for(uint32_t vertex = TREE_TRUNK_VERTICES; vertex < plain.vertex_count; ++vertex)
    {
        needles.add_point(read_tree_position(plain, vertex));
    }
    const auto original = plain.vertex_data;
    mesh::bake_canopy(plain, mesh::find_card_submeshes(plain), 0.0f);
    check(plain.canopy_bbox.min == needles.min && plain.canopy_bbox.max == needles.max,
          "the canopy is the box the leaf cards fill, the trunk left out");
    check(plain.vertex_data == original && plain.canopy_normals == 0.0f, "Canopy Normals of 0 keeps every normal");
    const auto plain_cards = mesh::find_card_submeshes(plain);
    const double card_area = get_test_card_area(plain, plain_cards, math::mat4(1.0f));
    check(card_area > 0.0 && std::abs(double(plain.canopy_leaf_area) - card_area) <= 1e-4 * card_area,
          "the leaf area is the leaf cards' faces' area, one side counted, the trunk left out");

    // Every needle bends toward the canopy's ellipsoid, turned out of it first: most needles face up, so the ones under
    // the middle turn over. The trunk keeps its normals.
    const auto reference = make_tree_load_data(true);
    for(const float strength : {1.0f, 0.5f})
    {
        auto bent = make_tree_load_data(true);
        mesh::bake_canopy(bent, mesh::find_card_submeshes(bent), strength);
        check(has_canopy_normals(bent, reference, strength) && is_same_trunk(bent, reference) && bent.canopy_normals == strength,
              "Canopy Normals of " + std::to_string(strength) +
                  " mixes the canopy's normal, projected on the line of each leaf card's normal, with the canopy's, "
                  "and turns the tangent frame with it; the trunk keeps its own");
    }

    // Under a node the canopy is found where the node places the cards, and the normals bend as they did, carried back
    // into the node's space: a quarter turn and a stretch along y leave the ellipsoid's normals the cards' own way.
    auto unplaced = make_tree_load_data(true);
    mesh::bake_canopy(unplaced, mesh::find_card_submeshes(unplaced), 1.0f);
    auto placed = make_tree_load_data(true);
    placed.root_node = std::make_unique<mesh::armature_node>();
    placed.root_node->submeshes = {0, 1};
    placed.root_node->local_transform.set_rotation(math::vec3(0.0f, 0.0f, -1.0f), math::vec3(0.0f, 1.0f, 0.0f), math::vec3(1.0f, 0.0f, 0.0f));
    placed.root_node->local_transform.set_scale(math::vec3(1.0f, 2.0f, 1.0f));
    const math::mat4 node = placed.root_node->local_transform.get_matrix();
    math::bbox moved;
    for(uint32_t vertex = TREE_TRUNK_VERTICES; vertex < placed.vertex_count; ++vertex)
    {
        moved.add_point(math::vec3(node * math::vec4(read_tree_position(placed, vertex), 1.0f)));
    }
    mesh::bake_canopy(placed, mesh::find_card_submeshes(placed), 1.0f);
    bool same_normals = true;
    for(uint32_t vertex = TREE_TRUNK_VERTICES; vertex < placed.vertex_count; ++vertex)
    {
        same_normals = same_normals && is_near(read_tree_attribute(placed, bgfx::Attrib::Normal, vertex),
                                               read_tree_attribute(unplaced, bgfx::Attrib::Normal, vertex),
                                               1e-3f);
    }
    check(is_near(placed.canopy_bbox.min, moved.min, 1e-4f) && is_near(placed.canopy_bbox.max, moved.max, 1e-4f),
          "the canopy of cards under a node is the box they fill in the mesh's root space");
    const double placed_area = get_test_card_area(placed, mesh::find_card_submeshes(placed), node);
    check(std::abs(double(placed.canopy_leaf_area) - placed_area) <= 1e-4 * placed_area && placed.canopy_leaf_area > unplaced.canopy_leaf_area,
          "the leaf area of cards under a stretching node is their area where the node places them");
    check(same_normals, "cards under a turned and stretched node bend as the same cards at the root do");

    // A plant without separate leaf cards is canopy whole: a sphere's normals, bent toward the sphere's, stay its own.
    auto sphere = make_split_sphere_load_data();
    auto sphere_reference = make_split_sphere_load_data();
    const auto sphere_cards = mesh::find_card_submeshes(sphere);
    mesh::bake_canopy(sphere, sphere_cards, 1.0f);
    bool keeps_normals = true;
    for(uint32_t vertex = 0; vertex < sphere.vertex_count; ++vertex)
    {
        keeps_normals = keeps_normals && is_near(read_tree_attribute(sphere, bgfx::Attrib::Normal, vertex),
                                                 math::normalize(read_tree_attribute(sphere_reference, bgfx::Attrib::Normal, vertex)),
                                                 2e-2f);
    }
    check(std::none_of(sphere_cards.begin(), sphere_cards.end(), [](bool card) { return card; }) &&
              is_near(sphere.canopy_bbox.min, sphere.bbox.min, 1e-4f) && is_near(sphere.canopy_bbox.max, sphere.bbox.max, 1e-4f) &&
              keeps_normals && sphere.canopy_normals == 1.0f,
          "a mesh without separate leaf cards is canopy whole, and a sphere's normals bent toward it stay its own");
    check(sphere.canopy_leaf_area == 0.0f, "a mesh without separate leaf cards has no leaf area");

    // A leaf has no front: a card turned over bends to the same normal, so the bend is continuous where a leaf turns
    // edge-on to the canopy.
    auto turned = make_tree_load_data(true);
    for(uint32_t vertex = TREE_TRUNK_VERTICES; vertex < turned.vertex_count; ++vertex)
    {
        const math::vec3 normal = -read_tree_attribute(turned, bgfx::Attrib::Normal, vertex);
        const float packed[4] = {normal.x, normal.y, normal.z, 0.0f};
        bgfx::vertexPack(packed, false, bgfx::Attrib::Normal, turned.vertex_format, turned.vertex_data.data(), vertex);
    }
    auto upright = make_tree_load_data(true);
    mesh::bake_canopy(turned, mesh::find_card_submeshes(turned), 0.3f);
    mesh::bake_canopy(upright, mesh::find_card_submeshes(upright), 0.3f);
    bool is_two_sided = true;
    for(uint32_t vertex = TREE_TRUNK_VERTICES; vertex < turned.vertex_count; ++vertex)
    {
        is_two_sided = is_two_sided && is_near(read_tree_attribute(turned, bgfx::Attrib::Normal, vertex),
                                               read_tree_attribute(upright, bgfx::Attrib::Normal, vertex),
                                               1e-4f);
    }
    check(is_two_sided, "cards turned over bend to the same normals: a leaf's normal counts as a line");

    // Tangents the file left out (zero) stay out, so the mesh still works them out when it loads.
    auto untangented = make_tree_load_data(true);
    const float zero[4] = {};
    for(uint32_t vertex = 0; vertex < untangented.vertex_count; ++vertex)
    {
        bgfx::vertexPack(zero, false, bgfx::Attrib::Tangent, untangented.vertex_format, untangented.vertex_data.data(), vertex);
        bgfx::vertexPack(zero, false, bgfx::Attrib::Bitangent, untangented.vertex_format, untangented.vertex_data.data(), vertex);
    }
    mesh::bake_canopy(untangented, mesh::find_card_submeshes(untangented), 1.0f);
    bool keeps_no_tangents = true;
    for(uint32_t vertex = TREE_TRUNK_VERTICES; vertex < untangented.vertex_count; ++vertex)
    {
        const math::vec3 outward = get_test_canopy_outward(untangented.canopy_bbox, read_tree_position(untangented, vertex));
        keeps_no_tangents = keeps_no_tangents && read_tree_attribute(untangented, bgfx::Attrib::Tangent, vertex) == math::vec3(0.0f) &&
                            read_tree_attribute(untangented, bgfx::Attrib::Bitangent, vertex) == math::vec3(0.0f) &&
                            is_near(read_tree_attribute(untangented, bgfx::Attrib::Normal, vertex), outward, 1e-4f);
    }
    check(keeps_no_tangents, "a card without tangents bends its normal and makes up no tangent frame");

    // A vertex the trunk shares with the leaf cards (welded where a branch meets its leaves) keeps its normal.
    auto welded = make_tree_load_data();
    const uint32_t shared_vertex = TREE_TRUNK_VERTICES;
    welded.triangle_data[0].indices[0] = shared_vertex;
    const math::vec3 shared_normal = read_tree_attribute(welded, bgfx::Attrib::Normal, shared_vertex);
    mesh::bake_canopy(welded, mesh::find_card_submeshes(welded), 1.0f);
    check(read_tree_attribute(welded, bgfx::Attrib::Normal, shared_vertex) == shared_normal &&
              read_tree_attribute(welded, bgfx::Attrib::Normal, shared_vertex + 1) != shared_normal,
          "a leaf card vertex the trunk shares keeps its normal; the card's others bend");

    // A mesh whose vertices morph keeps its normals and gets no canopy.
    auto morphing = make_tree_load_data();
    morphing.morph_targets.targets.emplace_back();
    mesh::bake_canopy(morphing, mesh::find_card_submeshes(morphing), 1.0f);
    check(!morphing.canopy_bbox.is_populated() && morphing.vertex_data == original && morphing.canopy_normals == 0.0f,
          "a mesh with morph targets keeps its normals and gets no canopy");
}

void test_lod_screen_sizes()
{
    check(resolve_lod_screen_sizes({}, {}, 4) == std::vector<float>{1.0f, 0.3f, 0.15f, 0.075f} &&
              resolve_lod_screen_sizes({}, {}, 0).empty(),
          "the default sizes are the whole view, 0.3, then half of the one before");
    check(resolve_lod_screen_sizes({1.0f, 0.5f}, {}, 4) == std::vector<float>{1.0f, 0.5f, 0.15f, 0.075f},
          "a level past the list's end takes its default size");
    check(resolve_lod_screen_sizes({1.0f, 0.1f}, {}, 4) == std::vector<float>{1.0f, 0.1f, 0.1f, 0.075f},
          "a size above the one before it is held at that");
    check(resolve_lod_screen_sizes({1.0f, 0.5f, 0.4f, 0.2f, 0.1f}, {}, 2) == std::vector<float>{1.0f, 0.5f},
          "sizes past the last level are left out");
    const float not_a_number = std::numeric_limits<float>::quiet_NaN();
    check(resolve_lod_screen_sizes({1.0f, not_a_number, -1.0f}, {}, 3) == std::vector<float>{1.0f, 0.3f, 0.0f},
          "a size that is no number takes the default, and none is below 0");
}

/// How many pixels of a 90 degree view 1080 pixels high an error of @p error diameters covers, on the closest side of a
/// sphere that covers @p screen_size of the view.
auto get_error_pixels(float error, float screen_size) -> float
{
    return 1080.0f * error / (1.0f / screen_size - 1.0f);
}

void test_unseen_errors_give_larger_sizes()
{
    for(const float error : {0.0001f, 0.001f, 0.01f, 0.1f})
    {
        check(std::abs(get_error_pixels(error, get_unseen_error_screen_size(error)) - 1.0f) < 0.02f,
              std::to_string(error) + ": the error covers a pixel at its size");
    }
    check(get_unseen_error_screen_size(0.0f) == 1.0f && get_unseen_error_screen_size(-1.0f) == 1.0f &&
              get_unseen_error_screen_size(std::numeric_limits<float>::quiet_NaN()) == 0.0f,
          "no error is never seen, and one that is no number says nothing");
    const lod_unseen_sizes unseen{0.0f, 0.7f, 0.1f};
    check(resolve_lod_screen_sizes({}, unseen, 4) == std::vector<float>{1.0f, 0.7f, 0.15f, 0.075f},
          "a level takes over at the larger of its default size and the one its error is unseen at");
    check(resolve_lod_screen_sizes({1.0f, 0.2f}, unseen, 3) == std::vector<float>{1.0f, 0.2f, 0.15f},
          "a size of its own goes before both");
    check_eq(resolve_lod_screen_sizes({}, unseen, MAX_KEPT_LOD_SIZES + 2).size(), size_t(MAX_KEPT_LOD_SIZES + 2),
             "levels past the kept ones have sizes too");
}

/// A view at the origin where get_box_at's boxes cover their size.
auto make_level_view() -> camera
{
    camera view;
    view.set_fov(90.0f);
    view.set_aspect_ratio(1.0f);
    return view;
}

/// A box that covers @p screen_size of make_level_view's height: at 90 degrees a bounding sphere of radius r covers
/// r / distance of it.
auto get_box_at(float screen_size) -> math::bbox
{
    const math::bbox box(math::vec3(-1.0f), math::vec3(1.0f));
    const math::vec3 offset(0.0f, 0.0f, math::length(box.get_extents()) / screen_size);
    return math::bbox(box.min + offset, box.max + offset);
}

/// The level @p drawn chooses where it covers @p screen_size of the view's height.
auto get_level_at(const model& drawn, float screen_size) -> uint32_t
{
    return drawn.compute_lod_index(get_box_at(screen_size), make_level_view());
}

/// The level @p drawn draws where it covers @p screen_size of the height of a view it drew level @p last_level in.
auto get_next_level_at(const model& drawn, float screen_size, uint32_t last_level) -> uint32_t
{
    lod_data data;
    data.current_lod_index = last_level;
    data.target_lod_index = last_level;
    check(drawn.calculate_lod_data(data, get_box_at(screen_size), make_level_view(), 0.0f), "the model is drawn");
    return data.current_lod_index;
}

/// Publishes a tree as the asset @p id, with the levels an import with @p options makes or its first one alone.
auto publish_tree(const std::string& id, bool has_lods, const lod_options& options = {}) -> asset_handle<mesh>
{
    auto data = make_tree_load_data();
    if(has_lods)
    {
        mesh::generate_lods_for_load_data(data, mesh::generate_default_lod_configs(data, 0.01f), options);
    }
    return test::publish_mesh(id, std::move(data));
}

void test_model_levels_follow_their_sizes()
{
    model drawn;
    drawn.set_lods({publish_tree("test/lod_sizes/level_0", false),
                    publish_tree("test/lod_sizes/level_1", false),
                    publish_tree("test/lod_sizes/level_2", false)});
    check(get_level_at(drawn, 0.35f) == 0 && get_level_at(drawn, 0.25f) == 1 && get_level_at(drawn, 0.1f) == 2,
          "a model without sizes of its own takes the default ones");
    check(get_next_level_at(drawn, 0.35f, 2) == 0 && get_next_level_at(drawn, 0.25f, 0) == 1 &&
              get_next_level_at(drawn, 0.1f, 0) == 2,
          "a view draws the level the size chooses");
    check(get_next_level_at(drawn, 0.303f, 0) == 0 && get_next_level_at(drawn, 0.303f, 1) == 1,
          "a model close to a level's size stays on the level it is on");
    const model before = drawn;
    drawn.set_lod_screen_sizes({1.0f, 0.6f, 0.2f});
    check(get_level_at(drawn, 0.65f) == 0 && get_level_at(drawn, 0.35f) == 1 && get_level_at(drawn, 0.18f) == 2,
          "each level takes over at the size set for it");
    check((drawn.get_changes_from(before) & render_change::geometry) != render_change::none,
          "new sizes change what the model draws");
    drawn.set_lod_screen_sizes({});
    check(drawn.get_lod_screen_sizes().empty() && get_level_at(drawn, 0.35f) == 0, "an empty list takes them back");
}

void test_model_takes_a_mesh_with_more_levels()
{
    const auto single = publish_tree("test/lod_sizes/single", false);
    const auto layered = publish_tree("test/lod_sizes/layered", true);
    const uint32_t last_level = layered.get()->get_lod_count() - 1;
    require(last_level > 0, "the tree has levels");
    model drawn;
    drawn.set_lod(single, 0);
    check(get_level_at(drawn, 0.001f) == 0 && get_next_level_at(drawn, 0.01f, 0) == 0,
          "a mesh of one level draws it at every size");
    drawn.set_lod(layered, 0);
    check(get_level_at(drawn, 0.001f) == last_level, "a mesh set in its place draws every level it has");
    // As an import brings them: into the mesh the model holds already.
    drawn.set_lod(single, 0);
    auto data = make_tree_load_data();
    mesh::generate_lods_for_load_data(data, mesh::generate_default_lod_configs(data, 0.01f));
    require(single.get()->load_mesh(std::move(data), false), "the tree loads again");
    check(get_level_at(drawn, 0.001f) == last_level, "its own mesh loaded again with levels draws them too");
}

/// A mesh of one submesh with the levels an import makes: a grid of @p rows by @p sides squares whose vertex at (across,
/// down), both 0 to 1, has the position and the normal @p place gives. With @p is_round its last column is its first one
/// again.
template<typename Place>
auto make_grid_load_data(bool is_round, const Place& place, uint32_t rows = 64, uint32_t sides = 128) -> mesh::load_data
{
    const uint32_t columns = is_round ? sides : sides + 1;
    mesh::load_data data;
    data.vertex_format.begin(bgfx::RendererType::Noop)
        .add(bgfx::Attrib::Position, 3, bgfx::AttribType::Float)
        .add(bgfx::Attrib::Normal, 3, bgfx::AttribType::Float)
        .add(bgfx::Attrib::TexCoord0, 2, bgfx::AttribType::Float)
        .end();
    data.vertex_count = (rows + 1) * columns;
    data.vertex_data.assign(size_t(data.vertex_count) * data.vertex_format.getStride(), 0u);
    data.bbox.reset();
    for(uint32_t vertex = 0; vertex < data.vertex_count; ++vertex)
    {
        const auto [position, normal] = place(float(vertex % columns) / float(sides), float(vertex / columns) / float(rows));
        pack_tree_vertex(data, vertex, position, normal, 0.0f, 0.0f);
    }
    for(uint32_t row = 0; row < rows; ++row)
    {
        for(uint32_t side = 0; side < sides; ++side)
        {
            const uint32_t a = row * columns + side;
            const uint32_t b = row * columns + (side + 1) % columns;
            data.triangle_data.emplace_back().indices = {a, b, a + columns};
            data.triangle_data.emplace_back().indices = {b, b + columns, a + columns};
        }
    }
    data.triangle_count = uint32_t(data.triangle_data.size());
    auto& whole = data.submeshes.emplace_back();
    whole.vertex_start = 0;
    whole.vertex_count = data.vertex_count;
    whole.face_start = 0;
    whole.face_count = data.triangle_count;
    whole.bbox = data.bbox;
    mesh::generate_lods_for_load_data(data, mesh::generate_default_lod_configs(data, 0.01f));
    return data;
}

/// The point of the sphere of the radius 1 at @p across of the way around and @p down of the way from pole to pole.
auto get_sphere_point(float across, float down) -> math::vec3
{
    const float turn = across * math::two_pi<float>();
    const float polar = down * math::pi<float>();
    return {std::sin(polar) * std::cos(turn), std::cos(polar), std::sin(polar) * std::sin(turn)};
}

/// A flat square of side 1.
auto make_flat_load_data(uint32_t rows = 64, uint32_t sides = 128) -> mesh::load_data
{
    const auto place = [](float across, float down) { return std::make_pair(math::vec3(across, 0.0f, down), math::vec3(0.0f, 1.0f, 0.0f)); };
    return make_grid_load_data(false, place, rows, sides);
}

/// A dense sphere of the radius 1 around the origin, without a seam.
auto make_dense_sphere_load_data() -> mesh::load_data
{
    return make_grid_load_data(true,
                               [](float across, float down)
                               {
                                   const math::vec3 out = get_sphere_point(across, down);
                                   return std::make_pair(out, out);
                               });
}

/// The position of every vertex of @p data.
auto read_positions_of(const mesh::load_data& data) -> std::vector<math::vec3>
{
    std::vector<math::vec3> positions(data.vertex_count);
    for(uint32_t vertex = 0; vertex < data.vertex_count; ++vertex)
    {
        positions[vertex] = read_tree_position(data, vertex);
    }
    return positions;
}

/// The corners of the full detail of @p data.
auto get_full_detail(const mesh::load_data& data) -> std::vector<uint32_t>
{
    std::vector<uint32_t> corners;
    for(const auto& face : data.triangle_data)
    {
        corners.insert(corners.end(), face.indices.begin(), face.indices.end());
    }
    return corners;
}

/// The point of the triangles of @p indices closest to the origin.
auto get_deepest_point(const std::vector<math::vec3>& positions, const std::vector<uint32_t>& indices) -> math::vec3
{
    math::vec3 deepest(std::numeric_limits<float>::max());
    for(size_t corner = 0; corner + 2 < indices.size(); corner += 3)
    {
        const math::vec3 closest = closest_point_on_triangle_reference(math::vec3(0.0f),
                                                                       positions[indices[corner]],
                                                                       positions[indices[corner + 1]],
                                                                       positions[indices[corner + 2]]);
        deepest = math::length(closest) < math::length(deepest) ? closest : deepest;
    }
    return deepest;
}

void test_levels_take_over_unseen()
{
    auto sphere = make_dense_sphere_load_data();
    require(sphere.lods.size() > 1, "the sphere has levels");
    const auto positions = read_positions_of(sphere);
    const auto full_detail = get_full_detail(sphere);
    // How far each level lies from full detail where it cuts deepest into the sphere, in diameters of the mesh's bounding
    // sphere, which screen sizes measure too: the one around its box.
    const float diameter = math::length(sphere.bbox.get_dimensions());
    std::vector<float> cuts{0.0f};
    for(const auto& lod : sphere.lods)
    {
        cuts.push_back(get_soup_distance(positions, full_detail, get_deepest_point(positions, lod.index_data)) / diameter);
    }
    const auto handle = test::publish_mesh("test/lod_sizes/sphere", std::move(sphere));
    const uint32_t lod_count = handle.get()->get_lod_count();
    const auto steps = resolve_lod_screen_sizes({}, {}, lod_count);
    const auto sizes = resolve_lod_screen_sizes({}, handle.get()->get_lod_unseen_sizes(), lod_count);
    check(sizes[1] > 1.1f * steps[1], "a level that looks the same as full detail takes over before its default size");
    for(uint32_t level = 1; level < lod_count; ++level)
    {
        const std::string name = "level " + std::to_string(level);
        check(sizes[level] >= steps[level], name + " takes over no later than at its default size");
        const float pixels = get_error_pixels(cuts[level], sizes[level]);
        check(sizes[level] == steps[level] || pixels < 1.0f, name + " cuts " + std::to_string(pixels) + " pixels where it takes over");
    }
}

/// A level of detail that draws the first @p face_count faces of @p data, which has one submesh.
auto make_lod_of_first_faces(const mesh::load_data& data, uint32_t face_count) -> mesh::lod_load_data
{
    mesh::lod_load_data level;
    level.index_data = get_full_detail(data);
    level.index_data.resize(size_t(face_count) * 3);
    level.face_count = face_count;
    level.submeshes = data.submeshes;
    level.submeshes.front().face_count = face_count;
    return level;
}

/// How far each vertex of the triangles @p from, or with @p is_level the middle of each edge and triangle too, lies from the
/// triangles @p to, the nearest first.
auto get_sorted_distances(const std::vector<math::vec3>& positions, const std::vector<uint32_t>& from, const std::vector<uint32_t>& to, bool is_level)
    -> std::vector<float>
{
    std::vector<float> distances;
    for(const uint32_t vertex : std::set<uint32_t>(from.begin(), from.end()))
    {
        distances.push_back(get_soup_distance(positions, to, positions[vertex]));
    }
    for(size_t corner = 0; is_level && corner + 2 < from.size(); corner += 3)
    {
        const math::vec3& a = positions[from[corner]];
        const math::vec3& b = positions[from[corner + 1]];
        const math::vec3& c = positions[from[corner + 2]];
        for(const auto& point : {(a + b) * 0.5f, (b + c) * 0.5f, (c + a) * 0.5f, (a + b + c) / 3.0f})
        {
            distances.push_back(get_soup_distance(positions, to, point));
        }
    }
    std::sort(distances.begin(), distances.end());
    return distances;
}

void test_shape_errors_are_real_distances()
{
    const auto place = [](float across, float down)
    {
        const math::vec3 out = get_sphere_point(across, down);
        return std::make_pair(out * (1.0f + 0.1f * std::sin(7.0f * out.x) * std::sin(9.0f * out.y)), out);
    };
    const auto bumpy = make_grid_load_data(true, place, 16, 32);
    require(bumpy.lods.size() > 1, "the bumpy ball has levels");
    const auto positions = read_positions_of(bumpy);
    const auto full_detail = get_full_detail(bumpy);
    const float diameter = math::length(bumpy.bbox.get_dimensions());
    for(size_t level = 0; level < bumpy.lods.size(); ++level)
    {
        const auto& lod = bumpy.lods[level];
        const auto lost = get_sorted_distances(positions, full_detail, lod.index_data, false);
        const auto added = get_sorted_distances(positions, lod.index_data, full_detail, true);
        const auto get_common = [](const std::vector<float>& distances) { return distances[size_t(double(distances.size() - 1) * 0.99)]; };
        const std::string name = "level " + std::to_string(level + 1);
        check_near(lod.shape_error, std::max(lost.back(), added.back()) / diameter, 1e-5f, name + " knows how far it lies from full detail");
        check_near(lod.common_shape_error,
                   std::max(get_common(lost), get_common(added)) / diameter,
                   1e-5f,
                   name + " knows how far all but a hundredth of it does");
    }
}

void test_shape_errors_see_lost_and_added_pieces()
{
    // A square of side 1 against its first half: the far edge lies half a side away.
    const float half_away = 0.5f / std::sqrt(2.0f);
    auto lost = make_flat_load_data(8, 8);
    lost.lods = {make_lod_of_first_faces(lost, lost.triangle_count / 2)};
    measure_lod_shape_errors(lost);
    check_near(lost.lods[0].shape_error, half_away, 1e-5f, "a level that loses half of its mesh lies that far from it");
    const auto handle = test::publish_mesh("test/lod_sizes/lost", std::move(lost));
    check(resolve_lod_screen_sizes({}, handle.get()->get_lod_unseen_sizes(), 2) == resolve_lod_screen_sizes({}, {}, 2),
          "it takes over at its default size");

    auto added = make_flat_load_data(8, 8);
    added.lods = {make_lod_of_first_faces(added, added.triangle_count)};
    added.triangle_count /= 2;
    added.triangle_data.resize(added.triangle_count);
    added.submeshes.front().face_count = added.triangle_count;
    measure_lod_shape_errors(added);
    check_near(added.lods[0].shape_error, 0.5f / std::sqrt(1.25f), 1e-5f, "a level that covers more than its mesh lies that far from it");
}

void test_broken_positions_are_no_known_error()
{
    for(const float broken : {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(), 1e30f})
    {
        auto square = make_flat_load_data(8, 8);
        square.lods = {make_lod_of_first_faces(square, square.triangle_count / 2)};
        const size_t offset = square.vertex_format.getOffset(bgfx::Attrib::Position);
        std::memcpy(square.vertex_data.data() + offset, &broken, sizeof(broken));
        measure_lod_shape_errors(square);
        const auto& lod = square.lods.front();
        check(std::isinf(lod.shape_error) && std::isinf(lod.common_shape_error),
              "a mesh with a vertex at " + std::to_string(broken) + " tells nothing of its levels");
    }
}

void test_every_picker_takes_unseen_sizes()
{
    const auto handle = test::publish_mesh("test/lod_sizes/picked_sphere", make_dense_sphere_load_data());
    const auto& unseen = handle.get()->get_lod_unseen_sizes();
    const uint32_t lod_count = handle.get()->get_lod_count();
    const auto sizes = resolve_lod_screen_sizes({}, unseen, lod_count);
    require(lod_count > 2 && sizes[1] > 0.3f, "its first level takes over before its default size");
    const float between = 0.5f * (sizes[1] + std::max(sizes[2], 0.3f));
    model drawn;
    drawn.set_lod(handle, 0);
    check(get_level_at(drawn, between) == 1 && get_next_level_at(drawn, between, 0) == 1, "a model draws it there");
    const float radius_squared = compute_bounds_screen_radius_squared(get_box_at(between), make_level_view());
    check(drawn.get_lod_switches().pick(radius_squared, 0.0f) == 1, "and so does what picks a level without the model");
    foliage_lod_table plants;
    plants.prepare(foliage_type{}, lod_count, false, unseen);
    check(plants.screen_sizes == sizes, "plants of the mesh draw the levels there too");
    drawn.set_lod_screen_sizes({1.0f, 0.1f});
    check(get_level_at(drawn, between) == 0 && get_next_level_at(drawn, between, 0) == 0, "a size of the model's own holds it back");
}

void test_dense_levels_are_counted()
{
    const auto count_dense = [](const mesh& shape, uint32_t least)
    {
        uint32_t dense_lods = 0;
        while(dense_lods < shape.get_lod_count() && shape.get_submesh(0, dense_lods)->face_count >= least)
        {
            ++dense_lods;
        }
        return dense_lods;
    };
    const auto sphere = test::publish_mesh("test/lod_sizes/dense_sphere", make_dense_sphere_load_data());
    const mesh& shape = *sphere.get();
    const uint32_t dense_lods = shape.get_submesh(0, 0)->dense_lods;
    check(dense_lods > 0 && dense_lods < shape.get_lod_count() && dense_lods == count_dense(shape, mesh::DEFAULT_MIN_CLUSTER_TRIANGLES),
          "a submesh knows how many of its levels have many triangles: " + std::to_string(dense_lods));
    auto fewer = make_dense_sphere_load_data();
    fewer.min_cluster_triangles = 256;
    const auto finer = test::publish_mesh("test/lod_sizes/dense_sphere_of_fewer", std::move(fewer));
    const uint32_t finer_lods = finer.get()->get_submesh(0, 0)->dense_lods;
    check(finer_lods > dense_lods && finer_lods == count_dense(*finer.get(), 256),
          "a mesh that asks for fewer triangles has more such levels: " + std::to_string(finer_lods));
    const auto flat = test::publish_mesh("test/lod_sizes/sparse_square", make_flat_load_data(8, 8));
    check(flat.get()->get_submesh(0, 0)->dense_lods == 0, "one with few triangles has no such level");
    auto any = make_flat_load_data(8, 8);
    any.min_cluster_triangles = 0;
    const auto all = test::publish_mesh("test/lod_sizes/sparse_square_of_any", std::move(any));
    check(all.get()->get_submesh(0, 0)->dense_lods == all.get()->get_lod_count(), "with 0 every level counts");
}

void test_bending_surfaces_keep_the_default_sizes()
{
    auto skinned = make_flat_load_data();
    test::skin_to_bone(skinned, "root");
    measure_lod_shape_errors(skinned);
    check(std::isinf(skinned.lods.front().shape_error) && std::isinf(skinned.lods.front().common_shape_error),
          "nothing measures a mesh that bends");
    const auto cape = test::publish_mesh("test/lod_sizes/cape", std::move(skinned));
    require(cape.get()->get_lod_count() > 1, "the skinned mesh has levels");
    check(cape.get()->get_lod_unseen_sizes() == lod_unseen_sizes{}, "a mesh its bones bend");

    const auto still = test::publish_mesh("test/lod_sizes/water", make_flat_load_data());
    const auto& known = still.get()->get_lod_unseen_sizes();
    model water;
    water.set_lod(still, 0);
    check(water.get_lod_unseen_sizes() == known && known != lod_unseen_sizes{}, "a still flat mesh knows its sizes");
    material_graph waves;
    ensure_material_graph_output(waves);
    auto& output = waves.nodes[size_t(find_material_graph_output(waves))];
    get_or_add_material_graph_input(output, "world_position_offset", {}).value = math::vec4(0.0f, 0.5f, 0.0f, 0.0f);
    auto moving = std::make_shared<graph_material>();
    moving->set_graph(waves);
    require(moving->uses_world_position_offset(), "the material moves the vertices");
    const auto moving_asset = test::publish_asset<material>("test/lod_sizes/waves", moving);
    water.set_shared_material(moving_asset, 0);
    check(water.get_lod_unseen_sizes() == lod_unseen_sizes{}, "one its material moves");
    const auto default_radius = math::square(resolve_lod_screen_sizes({}, {}, 2)[1] * 0.5f);
    check(water.get_lod_switches().radii_squared[0] == default_radius, "for its shadow too");

    foliage_type rocks;
    check(get_foliage_lod_unseen_sizes(rocks, *still.get(), {}) == known, "plants that stand still know the mesh's sizes");
    foliage_type grass;
    grass.wind_bend = 1.0f;
    check(get_foliage_lod_unseen_sizes(grass, *still.get(), {}) == lod_unseen_sizes{}, "not those the wind bends");
    rocks.materials = {moving_asset};
    check(get_foliage_lod_unseen_sizes(rocks, *still.get(), {}) == lod_unseen_sizes{}, "nor those a material moves");
}

void test_unseen_sizes_of_flat_meshes_and_leaves()
{
    const auto flat = test::publish_mesh("test/lod_sizes/flat", make_flat_load_data());
    const uint32_t flat_count = flat.get()->get_lod_count();
    require(flat_count > 1, "the flat mesh has levels");
    check(flat.get()->get_lod_unseen_sizes()[flat_count - 1] > 0.9f, "a flat mesh draws its coarsest level as soon as one may take over");

    lod_options keeps_area;
    keeps_area.preserve_area = true;
    const auto tree = publish_tree("test/lod_sizes/canopy", true, keeps_area);
    const uint32_t tree_count = tree.get()->get_lod_count();
    check(tree_count > 1 && resolve_lod_screen_sizes({}, tree.get()->get_lod_unseen_sizes(), tree_count) ==
                                resolve_lod_screen_sizes({}, {}, tree_count),
          "levels that drop leaf cards keep the default sizes");
}

/// Saves @p saved through the archives @p Out and @p In and gives what they load.
template<typename Out, typename In, typename T>
auto save_and_load(const T& saved, std::ios::openmode mode) -> T
{
    std::stringstream stream(std::ios::in | std::ios::out | mode);
    {
        Out ar(stream);
        try_save(ar, ser20::make_nvp("saved", saved));
    }
    T loaded;
    In ar(stream);
    check(try_load(ar, ser20::make_nvp("saved", loaded)), "what was saved loads");
    return loaded;
}

void test_levels_save_their_shape_errors()
{
    auto saved = make_flat_load_data();
    require(saved.lods.size() > 1, "the flat mesh has levels");
    saved.lods[0].shape_error = 0.25f;
    saved.lods[0].common_shape_error = 0.125f;
    saved.lods[1].shape_error = std::numeric_limits<float>::infinity();
    auto loaded = save_and_load<ser20::oarchive_binary_t, ser20::iarchive_binary_t>(saved, std::ios::binary);
    check(loaded.lods.size() == saved.lods.size() && loaded.lods[0].shape_error == 0.25f &&
              loaded.lods[0].common_shape_error == 0.125f && std::isinf(loaded.lods[1].shape_error),
          "a compiled mesh keeps how far its levels lie from full detail, and which nothing measured");
    const auto handle = test::publish_mesh("test/lod_sizes/loaded", std::move(loaded));
    const auto& sizes = handle.get()->get_lod_unseen_sizes();
    check(sizes[1] > 0.0f && sizes[2] == 0.0f, "a level nothing measured takes over at its default size");
}

void test_model_saves_its_sizes()
{
    model saved;
    saved.set_lod_screen_sizes({1.0f, 0.6f, 0.2f});
    saved.set_lod_selection_bias(1.0f);
    const auto is_same = [&](const model& loaded)
    {
        return loaded.get_lod_screen_sizes() == saved.get_lod_screen_sizes() &&
               loaded.get_lod_selection_bias() == saved.get_lod_selection_bias();
    };
    check(is_same(save_and_load<ser20::oarchive_associative_t, ser20::iarchive_associative_t>(saved, {})),
          "a scene file keeps the sizes");
    check(is_same(save_and_load<ser20::oarchive_binary_t, ser20::iarchive_binary_t>(saved, std::ios::binary)),
          "a copy keeps the sizes");
    std::stringstream old_file(R"({"model": {"lod_selection_bias": 1.0}})");
    model loaded;
    ser20::iarchive_associative_t ar(old_file);
    check(try_load(ar, ser20::make_nvp("model", loaded)) && loaded.get_lod_screen_sizes().empty() &&
              loaded.get_lod_selection_bias() == 1.0f,
          "a file saved without them takes the default ones");
}

void run_mesh_lods_suite(rtti::context& /*ctx*/)
{
    RUN_CASE(test_lod_screen_sizes());
    RUN_CASE(test_unseen_errors_give_larger_sizes());
    RUN_CASE(test_model_levels_follow_their_sizes());
    RUN_CASE(test_levels_take_over_unseen());
    RUN_CASE(test_shape_errors_are_real_distances());
    RUN_CASE(test_shape_errors_see_lost_and_added_pieces());
    RUN_CASE(test_broken_positions_are_no_known_error());
    RUN_CASE(test_levels_save_their_shape_errors());
    RUN_CASE(test_every_picker_takes_unseen_sizes());
    RUN_CASE(test_dense_levels_are_counted());
    RUN_CASE(test_bending_surfaces_keep_the_default_sizes());
    RUN_CASE(test_unseen_sizes_of_flat_meshes_and_leaves());
    RUN_CASE(test_model_takes_a_mesh_with_more_levels());
    RUN_CASE(test_model_saves_its_sizes());
    RUN_CASE(test_small_pieces_drop());
    RUN_CASE(test_seams_everywhere());
    RUN_CASE(test_preserve_area());
    RUN_CASE(test_mixed_pieces_fill_the_budget());
    RUN_CASE(test_canopy());
    RUN_CASE(test_trunk());
    RUN_CASE(test_branch_reach());
}

} // namespace

REGISTER_TEST_SUITE("mesh lods", run_mesh_lods_suite)
