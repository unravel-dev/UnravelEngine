/*
 * Validation suite for the fracture tool that cuts a destructible's pieces when its asset compiles.
 *
 * Runs inside the unravel-tests runner:
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite "destruction fracture"
 *
 * What it pins:
 *   - a closed cube cut by every pattern keeps its volume across the pieces, every piece is closed, every bond joins
 *     two different pieces once, and the pieces touch each other through bonds;
 *   - the pieces wind their triangles as the source does, clockwise or counter-clockwise;
 *   - the same recipe cuts the same pieces;
 *   - an open mesh is cut without a crash and says it is open;
 *   - a cell over a concave part makes separate pieces with no bond across the gap;
 *   - small pieces join a neighbour, radial cuts run through a panel's thickness, bricks follow their size, chunks
 *     group the pieces;
 *   - a chunk keeps its hull only while the hull stays close to its pieces' volume;
 *   - a recipe scaled to fewer pieces keeps its layout, and a cut within a limit of pieces (a profile's Max
 *     Destructible Pieces) gives no more by every pattern, keeps a closed cube whole, and says so when the recipe
 *     cannot cut that few;
 *   - a model with a distance field gives GI parts that list every piece once, inside one chunk and no wider than
 *     fracture::GI_PART_SIZE unless one piece, each with a field and cards no finer than the model's own field or its
 *     own size allows; a model without one gives none; the parts mesh is at the cut scale.
 */

#include "../tests.h"
#include "destruction_test_meshes.h"

#include <asset_compiler/fracture/destructible_build.h>
#include <asset_compiler/fracture/fracture.h>
#include <engine/meta/physics/destructible.hpp>
#include <engine/physics/backend/box3d/box3d_hull.h>

#include <box3d/collision.h>

#include <math/math.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <set>
#include <string>
#include <vector>

using namespace unravel::test;

using namespace unravel;

namespace
{

constexpr std::array<fracture_pattern, 5> ALL_PATTERNS{fracture_pattern::uniform,
                                                      fracture_pattern::clustered,
                                                      fracture_pattern::radial,
                                                      fracture_pattern::slices,
                                                      fracture_pattern::bricks};

/// The same mesh with every triangle turned the other way.
auto flip_winding(fracture::source_mesh mesh) -> fracture::source_mesh
{
    for(std::size_t t = 0; t + 2 < mesh.indices.size(); t += 3)
    {
        std::swap(mesh.indices[t + 1], mesh.indices[t + 2]);
    }
    return mesh;
}

/// A closed torus around the z axis: @p ring segments around the ring, @p tube around the tube.
auto make_torus(float major, float minor, std::uint32_t ring, std::uint32_t tube) -> fracture::source_mesh
{
    fracture::source_mesh mesh;
    const float two_pi = 6.28318530718f;
    for(std::uint32_t i = 0; i < ring; ++i)
    {
        const float a = two_pi * float(i) / float(ring);
        const math::vec3 centre(std::cos(a) * major, std::sin(a) * major, 0.0f);
        for(std::uint32_t j = 0; j < tube; ++j)
        {
            const float b = two_pi * float(j) / float(tube);
            const math::vec3 normal(std::cos(a) * std::cos(b), std::sin(a) * std::cos(b), std::sin(b));
            fracture::vertex made;
            made.position = centre + normal * minor;
            made.normal = normal;
            made.uv0 = math::vec2(float(i) / float(ring), float(j) / float(tube));
            mesh.vertices.push_back(made);
        }
    }
    for(std::uint32_t i = 0; i < ring; ++i)
    {
        for(std::uint32_t j = 0; j < tube; ++j)
        {
            const auto a = i * tube + j;
            const auto b = ((i + 1) % ring) * tube + j;
            const auto c = ((i + 1) % ring) * tube + (j + 1) % tube;
            const auto d = i * tube + (j + 1) % tube;
            mesh.indices.insert(mesh.indices.end(), {a, b, c, a, c, d});
            mesh.triangle_materials.insert(mesh.triangle_materials.end(), {0, 0});
        }
    }
    mesh.material_count = 1;
    return mesh;
}

/// A closed sphere of latitude and longitude bands.
auto make_sphere(float radius, std::uint32_t bands) -> fracture::source_mesh
{
    fracture::source_mesh mesh;
    const float pi = 3.14159265359f;
    const std::uint32_t around = bands * 2;
    for(std::uint32_t i = 0; i <= bands; ++i)
    {
        const float polar = pi * float(i) / float(bands);
        for(std::uint32_t j = 0; j < around; ++j)
        {
            const float azimuth = 2.0f * pi * float(j) / float(around);
            const math::vec3 normal(std::sin(polar) * std::cos(azimuth), std::cos(polar), std::sin(polar) * std::sin(azimuth));
            fracture::vertex made;
            made.position = normal * radius;
            made.normal = normal;
            mesh.vertices.push_back(made);
        }
    }
    for(std::uint32_t i = 0; i < bands; ++i)
    {
        for(std::uint32_t j = 0; j < around; ++j)
        {
            const auto a = i * around + j;
            const auto b = i * around + (j + 1) % around;
            const auto c = (i + 1) * around + (j + 1) % around;
            const auto d = (i + 1) * around + j;
            // The poles' rows share one point each: their degenerate triangles are skipped by the cut.
            mesh.indices.insert(mesh.indices.end(), {a, b, c, a, c, d});
            mesh.triangle_materials.insert(mesh.triangle_materials.end(), {0, 0});
        }
    }
    mesh.material_count = 1;
    return mesh;
}

/// The volume a closed mesh holds, positive when it winds counter-clockwise.
auto mesh_volume(const fracture::source_mesh& mesh) -> float
{
    double volume_6 = 0.0;
    for(std::size_t t = 0; t + 2 < mesh.indices.size(); t += 3)
    {
        const math::dvec3 a(mesh.vertices[mesh.indices[t]].position);
        const math::dvec3 b(mesh.vertices[mesh.indices[t + 1]].position);
        const math::dvec3 c(mesh.vertices[mesh.indices[t + 2]].position);
        volume_6 += math::dot(a, math::cross(b, c));
    }
    return float(volume_6 / 6.0);
}

auto total_volume(const fracture::result& cut) -> float
{
    float total = 0.0f;
    for(const auto& item : cut.pieces)
    {
        total += item.volume;
    }
    return total;
}

/// Whether every piece reaches every other through bonds.
auto is_connected(const fracture::result& cut) -> bool
{
    if(cut.pieces.empty())
    {
        return false;
    }
    std::vector<std::vector<std::uint32_t>> links(cut.pieces.size());
    for(const auto& item : cut.bonds)
    {
        links[item.a].push_back(item.b);
        links[item.b].push_back(item.a);
    }
    std::vector<std::uint8_t> seen(cut.pieces.size(), 0);
    std::vector<std::uint32_t> open{0};
    seen[0] = 1;
    std::size_t reached = 1;
    while(!open.empty())
    {
        const auto current = open.back();
        open.pop_back();
        for(const auto next : links[current])
        {
            if(seen[next] == 0)
            {
                seen[next] = 1;
                ++reached;
                open.push_back(next);
            }
        }
    }
    return reached == cut.pieces.size();
}

/// Whether the pieces wind their triangles as the source's normals say: counter-clockwise unless @p clockwise.
auto pieces_wind(const fracture::result& cut, bool clockwise) -> bool
{
    for(const auto& item : cut.pieces)
    {
        for(std::size_t t = 0; t + 2 < item.indices.size(); t += 3)
        {
            const auto& a = item.vertices[item.indices[t]];
            const auto& b = item.vertices[item.indices[t + 1]];
            const auto& c = item.vertices[item.indices[t + 2]];
            const auto geometric = math::cross(b.position - a.position, c.position - a.position);
            if(math::length(geometric) < 1e-8f)
            {
                continue;
            }
            const float agreement = math::dot(geometric, a.normal + b.normal + c.normal);
            if(clockwise ? agreement > 0.0f : agreement < 0.0f)
            {
                return false;
            }
        }
    }
    return true;
}

void check_well_formed(const fracture::result& cut, float expected_volume, const std::string& what)
{
    require(!cut.pieces.empty(), what + ": the cut made pieces");
    check_near(total_volume(cut), expected_volume, expected_volume * 0.002f, what + ": the pieces keep the volume");
    const bool all_closed = std::all_of(cut.pieces.begin(),
                                        cut.pieces.end(),
                                        [](const fracture::piece& item)
                                        {
                                            return item.closed;
                                        });
    check(all_closed, what + ": every piece is closed");
    const bool all_positive = std::all_of(cut.pieces.begin(),
                                          cut.pieces.end(),
                                          [](const fracture::piece& item)
                                          {
                                              return item.volume > 0.0f && item.hull_points.size() >= 4;
                                          });
    check(all_positive, what + ": every piece has volume and corners");
    std::set<std::pair<std::uint32_t, std::uint32_t>> pairs;
    bool bonds_valid = true;
    for(const auto& item : cut.bonds)
    {
        bonds_valid = bonds_valid && item.a < item.b && item.b < cut.pieces.size() && item.area > 0.0f &&
                      pairs.emplace(item.a, item.b).second;
    }
    check(bonds_valid, what + ": every bond joins two different pieces once");
    check(is_connected(cut), what + ": the pieces of one solid all touch through bonds");
    check(cut.open_cap_outlines == 0, what + ": every cut face closed");
}

void test_cube_by_every_pattern()
{
    const auto cube = make_box(math::vec3(-1.0f), math::vec3(1.0f));
    for(const auto pattern : ALL_PATTERNS)
    {
        destructible_recipe recipe;
        recipe.pattern = pattern;
        recipe.piece_count = 20;
        recipe.radial_rings = 2;
        recipe.radial_sectors = 6;
        recipe.slice_count = 5;
        recipe.brick_size = math::vec3(0.7f, 0.5f, 1.2f);
        const auto cut = fracture::cut_mesh(cube, recipe);
        const auto what = "pattern " + std::to_string(int(pattern));
        check_well_formed(cut, 8.0f, what);
        check(cut.pieces.size() > 3, what + ": the cube breaks into several pieces");
        check_eq(cut.open_edge_count, 0u, what + ": a closed cube has no open edge");
        check(pieces_wind(cut, false), what + ": the pieces keep the source's winding");
    }
}

void test_cut_for_scale()
{
    // A unit cube cut for the scale of a wall gives the pieces of the wall itself, brought into the cube's space.
    const math::vec3 scale(2.0f, 2.0f, 0.3f);
    const auto cube = make_box(math::vec3(-0.5f), math::vec3(0.5f));
    const auto wall = make_box(math::vec3(-0.5f) * scale, math::vec3(0.5f) * scale);
    destructible_recipe recipe;
    recipe.piece_count = 24;
    recipe.seed = 3;
    const auto direct = fracture::cut_mesh(wall, recipe);
    recipe.cut_scale = scale;
    const auto scaled = fracture::cut_mesh(cube, recipe);
    check_well_formed(scaled, 1.0f, "cube cut for a wall's scale");
    require(scaled.pieces.size() == direct.pieces.size() && scaled.bonds.size() == direct.bonds.size(),
            "cutting for a scale cuts the pieces and bonds of the stretched model");
    const float volume_scale = scale.x * scale.y * scale.z;
    bool same_pieces = true;
    for(std::size_t p = 0; p < direct.pieces.size(); ++p)
    {
        const auto& a = scaled.pieces[p];
        const auto& b = direct.pieces[p];
        same_pieces = same_pieces && std::abs(a.volume * volume_scale - b.volume) <= b.volume * 1e-3f + 1e-6f &&
                      math::length(a.center_of_mass * scale - b.center_of_mass) <= 1e-3f;
    }
    check(same_pieces, "each piece is the stretched model's piece in the model's own space");
    bool same_bonds = true;
    for(std::size_t i = 0; i < direct.bonds.size(); ++i)
    {
        const auto& a = scaled.bonds[i];
        const auto& b = direct.bonds[i];
        const float world_area = a.area * volume_scale * math::length(a.normal / scale);
        same_bonds = same_bonds && a.a == b.a && a.b == b.b && std::abs(world_area - b.area) <= b.area * 2e-3f + 1e-6f &&
                     std::abs(math::length(a.normal) - 1.0f) < 1e-4f;
    }
    check(same_bonds, "each bond's face, stretched back, has the area of the stretched model's face");
}

void test_clockwise_source()
{
    const auto cube = flip_winding(make_box(math::vec3(-1.0f), math::vec3(1.0f)));
    destructible_recipe recipe;
    recipe.piece_count = 12;
    const auto cut = fracture::cut_mesh(cube, recipe);
    check_well_formed(cut, 8.0f, "clockwise cube");
    check(pieces_wind(cut, true), "pieces of a clockwise source wind clockwise");
}

void test_same_recipe_same_pieces()
{
    const auto cube = make_box(math::vec3(-0.5f, 0.0f, -0.5f), math::vec3(0.5f, 2.0f, 0.5f));
    destructible_recipe recipe;
    recipe.pattern = fracture_pattern::clustered;
    recipe.piece_count = 30;
    recipe.seed = 7;
    const auto first = fracture::cut_mesh(cube, recipe);
    const auto second = fracture::cut_mesh(cube, recipe);
    require(first.pieces.size() == second.pieces.size(), "the same recipe cuts as many pieces");
    bool same = first.bonds.size() == second.bonds.size();
    for(std::size_t p = 0; same && p < first.pieces.size(); ++p)
    {
        const auto& a = first.pieces[p];
        const auto& b = second.pieces[p];
        same = a.indices == b.indices && a.vertices.size() == b.vertices.size() && a.volume == b.volume &&
               a.center_of_mass == b.center_of_mass;
        for(std::size_t v = 0; same && v < a.vertices.size(); ++v)
        {
            same = a.vertices[v].position == b.vertices[v].position;
        }
    }
    check(same, "the same recipe cuts the same pieces");

    recipe.seed = 8;
    const auto other = fracture::cut_mesh(cube, recipe);
    const bool differs = other.pieces.size() != first.pieces.size() ||
                         other.pieces.front().center_of_mass != first.pieces.front().center_of_mass;
    check(differs, "another seed cuts other pieces");
}

void test_open_mesh()
{
    fracture::source_mesh plane;
    for(const auto& corner : {math::vec3(-1, 0, -1), math::vec3(-1, 0, 1), math::vec3(1, 0, 1), math::vec3(1, 0, -1)})
    {
        fracture::vertex made;
        made.position = corner;
        made.normal = math::vec3(0, 1, 0);
        plane.vertices.push_back(made);
    }
    plane.indices = {0, 1, 2, 0, 2, 3};
    plane.triangle_materials = {0, 0};
    destructible_recipe recipe;
    recipe.piece_count = 8;
    const auto cut = fracture::cut_mesh(plane, recipe);
    check_eq(cut.open_edge_count, 4u, "a plane is open: it has four open edges");
    check(!cut.warnings.empty(), "an open mesh is warned about");
}

void test_concave_islands()
{
    // A U: a base and two pillars, cut by horizontal slabs. Each slab above the base holds both pillars.
    fracture::source_mesh u_shape;
    add_box(u_shape, math::vec3(-1.5f, 0.0f, -0.5f), math::vec3(1.5f, 1.0f, 0.5f));
    add_box(u_shape, math::vec3(-1.5f, 1.0f, -0.5f), math::vec3(-0.5f, 4.0f, 0.5f));
    add_box(u_shape, math::vec3(0.5f, 1.0f, -0.5f), math::vec3(1.5f, 4.0f, 0.5f));
    destructible_recipe recipe;
    recipe.pattern = fracture_pattern::slices;
    recipe.slice_axis = fracture_axis::y;
    recipe.slice_count = 3;
    recipe.slice_jitter = 0.0f;
    const auto cut = fracture::cut_mesh(u_shape, recipe);
    require(!cut.pieces.empty(), "the U is cut");

    // The three boxes share faces without sharing vertices, so the U reads as open: its volume still adds up.
    check_near(total_volume(cut), 9.0f, 0.05f, "the U keeps its volume");
    bool gap_bridged = false;
    for(const auto& item : cut.bonds)
    {
        const float xa = cut.pieces[item.a].center_of_mass.x;
        const float xb = cut.pieces[item.b].center_of_mass.x;
        const bool both_high = cut.pieces[item.a].bounds_min.y > 1.5f && cut.pieces[item.b].bounds_min.y > 1.5f;
        if(both_high && xa * xb < 0.0f)
        {
            gap_bridged = true;
        }
    }
    check(!gap_bridged, "no bond crosses the gap between the pillars");
    const auto left_pillar_pieces = std::count_if(cut.pieces.begin(),
                                                  cut.pieces.end(),
                                                  [](const fracture::piece& item)
                                                  {
                                                      return item.bounds_min.y > 1.5f && item.center_of_mass.x < 0.0f;
                                                  });
    const auto right_pillar_pieces = std::count_if(cut.pieces.begin(),
                                                   cut.pieces.end(),
                                                   [](const fracture::piece& item)
                                                   {
                                                       return item.bounds_min.y > 1.5f && item.center_of_mass.x > 0.0f;
                                                   });
    check(left_pillar_pieces > 0 && right_pillar_pieces > 0, "a slab over both pillars makes a piece in each");
}

void test_small_pieces_join()
{
    const auto cube = make_box(math::vec3(-1.0f), math::vec3(1.0f));
    destructible_recipe recipe;
    recipe.piece_count = 40;
    const auto plain = fracture::cut_mesh(cube, recipe);
    recipe.min_piece_volume = 0.3f;
    const auto merged = fracture::cut_mesh(cube, recipe);
    check(merged.merged_piece_count > 0, "pieces below the minimum join a neighbour");
    check(merged.pieces.size() + merged.merged_piece_count == plain.pieces.size(),
          "every joined piece leaves the count");
    check_well_formed(merged, 8.0f, "joined pieces");
    const bool all_large = std::all_of(merged.pieces.begin(),
                                       merged.pieces.end(),
                                       [](const fracture::piece& item)
                                       {
                                           return item.volume >= 0.3f;
                                       });
    check(all_large, "no piece is left below the minimum");
}

void test_radial_through_panel()
{
    const auto panel = make_box(math::vec3(-1.0f, 0.0f, -0.02f), math::vec3(1.0f, 2.0f, 0.02f));
    destructible_recipe recipe;
    recipe.pattern = fracture_pattern::radial;
    recipe.radial_rings = 3;
    recipe.radial_sectors = 8;
    const auto cut = fracture::cut_mesh(panel, recipe);
    check_well_formed(cut, 2.0f * 2.0f * 0.04f, "radial panel");
    const bool through = std::all_of(cut.pieces.begin(),
                                     cut.pieces.end(),
                                     [](const fracture::piece& item)
                                     {
                                         return item.bounds_min.z < -0.019f && item.bounds_max.z > 0.019f;
                                     });
    check(through, "radial cuts run through the panel's thinnest side");
}

void test_bricks_follow_size()
{
    // A wall 2 m long (x), 1 m high, 0.2 m deep: bricks 0.5 x 0.25 x 0.2 make 4 rows, 4 or 5 per row.
    const auto wall = make_box(math::vec3(-1.0f, 0.0f, -0.1f), math::vec3(1.0f, 1.0f, 0.1f));
    destructible_recipe recipe;
    recipe.pattern = fracture_pattern::bricks;
    recipe.brick_size = math::vec3(0.5f, 0.25f, 0.2f);
    recipe.brick_row_offset = 0.5f;
    const auto cut = fracture::cut_mesh(wall, recipe);
    check_well_formed(cut, 2.0f * 1.0f * 0.2f, "brick wall");
    check_eq(cut.pieces.size(), 18, "two rows of 4 bricks and two of 5");
    const bool brick_height = std::all_of(cut.pieces.begin(),
                                          cut.pieces.end(),
                                          [](const fracture::piece& item)
                                          {
                                              return std::abs((item.bounds_max.y - item.bounds_min.y) - 0.25f) < 1e-3f;
                                          });
    check(brick_height, "every brick is one row high");
}

/// How many pieces of @p cut fall in each chunk, by chunk number.
auto count_chunk_pieces(const fracture::result& cut) -> std::vector<std::uint32_t>
{
    std::vector<std::uint32_t> counts;
    for(const auto& item : cut.pieces)
    {
        if(item.chunk >= counts.size())
        {
            counts.resize(item.chunk + 1, 0);
        }
        ++counts[item.chunk];
    }
    return counts;
}

void test_chunks_group_pieces()
{
    const auto cube = make_box(math::vec3(-1.0f), math::vec3(1.0f));
    destructible_recipe recipe;
    recipe.piece_count = 60;
    recipe.chunk_count = 4;
    const auto cut = fracture::cut_mesh(cube, recipe);
    check_well_formed(cut, 8.0f, "chunked cube");
    const auto counts = count_chunk_pieces(cut);
    check(counts.size() >= 2 && counts.size() <= 4, "the pieces fall in up to four chunks");
    const bool no_gap = std::all_of(counts.begin(),
                                    counts.end(),
                                    [](std::uint32_t count)
                                    {
                                        return count > 0;
                                    });
    check(no_gap, "the chunks are numbered from 0 with no gap: each holds a piece");
}

void test_sphere()
{
    const auto sphere = make_sphere(1.0f, 16);
    const float volume = mesh_volume(sphere);
    destructible_recipe recipe;
    recipe.piece_count = 40;
    const auto cut = fracture::cut_mesh(sphere, recipe);
    check_well_formed(cut, volume, "sphere");
    check_eq(cut.open_edge_count, 0u, "a sphere with collapsed poles is closed");
    check(pieces_wind(cut, false), "sphere pieces keep the source's winding");
}

void test_torus_caps_with_holes()
{
    const auto torus = make_torus(1.0f, 0.35f, 48, 24);
    const float volume = mesh_volume(torus);

    // Slices across the axis cut rings: their faces have the tube's hole in the middle.
    destructible_recipe across;
    across.pattern = fracture_pattern::slices;
    across.slice_axis = fracture_axis::z;
    across.slice_count = 3;
    across.slice_jitter = 0.0f;
    const auto rings = fracture::cut_mesh(torus, across);
    check_well_formed(rings, volume, "torus slices");
    check_eq(rings.pieces.size(), 3, "three rings");

    // Cells cut the ring into pieces some of which come apart into two in one cell.
    destructible_recipe cells;
    cells.piece_count = 30;
    const auto pieces = fracture::cut_mesh(torus, cells);
    check_well_formed(pieces, volume, "torus cells");
}

void test_large_mesh_cost()
{
    const auto torus = make_torus(1.0f, 0.3f, 128, 48);
    destructible_recipe recipe;
    recipe.piece_count = 200;
    recipe.chunk_count = 8;
    const auto start = std::chrono::steady_clock::now();
    const auto cut = fracture::cut_mesh(torus, recipe);
    const float seconds = std::chrono::duration<float>(std::chrono::steady_clock::now() - start).count();
    check_well_formed(cut, mesh_volume(torus), "large torus");
    std::printf("  cutting a %zu triangle torus into %zu pieces took %.3f s\n",
                torus.indices.size() / 3,
                cut.pieces.size(),
                double(seconds));
}

void test_compiled_destructible()
{
    const auto cube = make_box(math::vec3(-1.0f), math::vec3(1.0f));
    destructible_recipe recipe;
    recipe.piece_count = 30;
    recipe.chunk_count = 3;
    const auto cut = fracture::cut_mesh(cube, recipe);
    auto asset = std::make_shared<destructible>();
    asset->recipe = recipe;
    std::string error;
    require(fracture::build_destructible(cut, cube, {}, *asset, error), "the cut builds a destructible: " + error);
    check_eq(asset->pieces.size(), cut.pieces.size(), "every piece is kept");
    check_eq(asset->bonds.size(), cut.bonds.size(), "every bond is kept");
    check_eq(asset->interior_slot, 1u, "the cut faces take the slot after the model's");

    const auto chunk_pieces = count_chunk_pieces(cut);
    bool chunks_in_order = asset->chunks.size() == chunk_pieces.size();
    std::uint32_t listed = 0;
    for(std::uint32_t c = 0; chunks_in_order && c < asset->chunks.size(); ++c)
    {
        const auto& item = asset->chunks[c];
        chunks_in_order = item.first_piece == listed && item.piece_count == chunk_pieces[c];
        listed += item.piece_count;
    }
    check(chunks_in_order && listed == asset->pieces.size(),
          "the pieces of each chunk of the cut are one range, chunk by chunk");

    bool chunk_hulls_valid = asset->chunks.size() >= 2;
    for(std::uint32_t c = 0; c < asset->chunks.size(); ++c)
    {
        const auto* hull = reinterpret_cast<const b3HullData*>(asset->get_chunk_hull(c));
        chunk_hulls_valid = chunk_hulls_valid && hull != nullptr && hull->version == B3_HULL_VERSION;
    }
    check(chunk_hulls_valid, "every chunk of a cube cut in chunks has a Box3D hull");

    bool bonds_listed = true;
    for(std::uint32_t p = 0; p < asset->pieces.size(); ++p)
    {
        const auto* links = asset->get_piece_bonds(p);
        for(std::uint32_t k = 0; k < asset->pieces[p].bond_count; ++k)
        {
            const auto& item = asset->bonds[links[k]];
            bonds_listed = bonds_listed && (item.a == p || item.b == p);
        }
    }
    check(bonds_listed, "every piece lists its own bonds");

    bool hulls_valid = true;
    for(std::uint32_t p = 0; p < asset->pieces.size(); ++p)
    {
        const auto* bytes = asset->get_piece_hull(p);
        const auto* hull = reinterpret_cast<const b3HullData*>(bytes);
        hulls_valid = hulls_valid && hull != nullptr && hull->version == B3_HULL_VERSION && hull->hash != 0 &&
                      (reinterpret_cast<std::uintptr_t>(bytes) & 15u) == 0;
    }
    check(hulls_valid, "every piece has a Box3D hull on a 16-byte boundary");
    std::size_t piece_corners = 0;
    for(const auto& item : asset->pieces)
    {
        piece_corners += item.hull_point_count;
    }
    check_eq(asset->hull_points.size(), piece_corners, "the hull corners are the pieces' alone");

    auto compound_copy = asset->compound_bytes;
    const auto* compound = b3ConvertBytesToCompound(compound_copy.data(), int(compound_copy.size()));
    require(compound != nullptr, "the compound loads back in Box3D");
    check_eq(compound->hullCount, int(asset->pieces.size()), "the compound holds every piece hull");

    const auto& skin = asset->pieces_mesh_data.skin_data;
    check_eq(skin.get_bones().size(), asset->pieces.size(), "the pieces mesh has a bone per piece");
    check(asset->pieces_mesh_data.skin_is_prepared, "the pieces mesh is skinned when it compiles");
    check(asset->pieces_mesh_data.vertex_format.has(bgfx::Attrib::Indices), "the pieces mesh carries bone indices");

    const auto path = temp_path("cube.destructible.asset").string();
    save_to_file_bin(path, asset);
    auto loaded = std::make_shared<destructible>();
    require(load_from_file_bin(path, loaded), "the compiled destructible loads");
    check_eq(loaded->pieces.size(), asset->pieces.size(), "the loaded asset has every piece");
    check(loaded->hull_bytes.size() == asset->hull_bytes.size() &&
              std::memcmp(loaded->hull_bytes.data(), asset->hull_bytes.data(), asset->hull_bytes.size()) == 0,
          "the hulls load as they were saved");
    check_eq(loaded->pieces_mesh_data.vertex_count, asset->pieces_mesh_data.vertex_count, "the pieces mesh loads");
    check_eq(loaded->recipe.piece_count, 30u, "the recipe loads");
}

/// Whether @p a and @p b hold the same hull, byte for byte.
auto is_same_hull(const b3HullData* a, const b3HullData* b) -> bool
{
    return a != nullptr && b != nullptr && a->byteCount == b->byteCount && std::memcmp(a, b, a->byteCount) == 0;
}

/// Whether the compound in @p bytes holds every piece hull of @p asset as Box3D stretches it to @p scale.
auto is_compound_hull_of_every_piece(const destructible& asset, const std::uint8_t* bytes, std::size_t size, math::vec3 scale)
    -> bool
{
    const auto piece_count = static_cast<std::uint32_t>(asset.pieces.size());
    const auto hulls = box3d::find_compound_piece_hulls(bytes, size, piece_count);
    if(hulls.size() != piece_count)
    {
        return false;
    }
    for(std::uint32_t p = 0; p < piece_count; ++p)
    {
        const auto* own = reinterpret_cast<const b3HullData*>(asset.get_piece_hull(p));
        b3HullData* stretched = b3CloneAndTransformHull(own, b3Transform_identity, b3Vec3{scale.x, scale.y, scale.z});
        const bool same = is_same_hull(hulls[p], stretched);
        b3DestroyHull(stretched);
        if(!same)
        {
            return false;
        }
    }
    return true;
}

/// How many of a destructible's chunks keep a hull, and whether each of those is close to its pieces.
struct chunk_hull_count
{
    std::uint32_t kept{0};
    bool all_close{true};
};

/// The chunk hulls of @p asset: each kept one should hold at most MAX_CHUNK_HULL_GROWTH times the volume of its pieces.
auto count_chunk_hulls(const destructible& asset) -> chunk_hull_count
{
    chunk_hull_count count;
    for(std::uint32_t c = 0; c < asset.chunks.size(); ++c)
    {
        const auto* hull = reinterpret_cast<const b3HullData*>(asset.get_chunk_hull(c));
        if(hull == nullptr)
        {
            continue;
        }
        ++count.kept;
        const auto& item = asset.chunks[c];
        float volume = 0.0f;
        for(std::uint32_t p = item.first_piece; p < item.first_piece + item.piece_count; ++p)
        {
            volume += asset.pieces[p].volume;
        }
        count.all_close = count.all_close && hull->volume <= fracture::MAX_CHUNK_HULL_GROWTH * volume;
    }
    return count;
}

void test_chunk_hulls_stay_close_to_their_pieces()
{
    const auto ring = make_torus(1.0f, 0.1f, 48, 16);
    std::string error;
    // A third of a thin ring bends around its hole: a hull around it would fill the hole.
    destructible_recipe thirds;
    thirds.piece_count = 60;
    thirds.chunk_count = 3;
    const auto wide = std::make_shared<destructible>();
    wide->recipe = thirds;
    require(fracture::build_destructible(fracture::cut_mesh(ring, thirds), ring, {}, *wide, error),
            "the ring in thirds builds a destructible: " + error);
    const auto wide_hulls = count_chunk_hulls(*wide);
    check(wide->chunks.size() >= 2 && wide_hulls.kept < wide->chunks.size(),
          "a chunk that bends around the ring's hole keeps no hull, " + std::to_string(wide_hulls.kept) + " of " +
              std::to_string(wide->chunks.size()) + " kept");
    check(wide_hulls.all_close, "every hull a chunk of the ring in thirds keeps is close to its pieces");

    // Short arcs of the ring are nearly straight: their hulls fit them.
    destructible_recipe arcs;
    arcs.piece_count = 120;
    arcs.chunk_count = 24;
    const auto narrow = std::make_shared<destructible>();
    narrow->recipe = arcs;
    require(fracture::build_destructible(fracture::cut_mesh(ring, arcs), ring, {}, *narrow, error),
            "the ring in arcs builds a destructible: " + error);
    const auto narrow_hulls = count_chunk_hulls(*narrow);
    check(narrow_hulls.kept * 2 > narrow->chunks.size(),
          "most short arcs of the ring keep their hulls, " + std::to_string(narrow_hulls.kept) + " of " +
              std::to_string(narrow->chunks.size()) + " kept");
    check(narrow_hulls.all_close, "every hull a short arc keeps is close to its pieces");
}

void test_compound_holds_each_piece_hull_at_its_scale()
{
    const auto cube = make_box(math::vec3(-0.5f), math::vec3(0.5f));
    destructible_recipe recipe;
    recipe.piece_count = 40;
    recipe.cut_scale = {4.0f, 3.0f, 0.3f};
    const auto cut = fracture::cut_mesh(cube, recipe);
    auto asset = std::make_shared<destructible>();
    asset->recipe = recipe;
    std::string error;
    require(fracture::build_destructible(cut, cube, {}, *asset, error), "the cut builds a destructible: " + error);
    // A broken object's pieces take these hulls as they are, in place of a stretched copy each.
    check(is_compound_hull_of_every_piece(*asset,
                                          asset->compound_bytes.data(),
                                          asset->compound_bytes.size(),
                                          recipe.get_cut_scale()),
          "the compiled compound holds piece k's hull, stretched to the cut scale, as child of piece k");

    // An object at another scale has a compound of its own made at that scale.
    const math::vec3 other_scale{2.0f, 1.0f, 0.5f};
    std::vector<const b3HullData*> own_hulls;
    for(std::uint32_t p = 0; p < asset->pieces.size(); ++p)
    {
        own_hulls.push_back(reinterpret_cast<const b3HullData*>(asset->get_piece_hull(p)));
    }
    const auto made = box3d::make_piece_compound_bytes(own_hulls.data(),
                                                       std::uint32_t(own_hulls.size()),
                                                       b3Vec3{other_scale.x, other_scale.y, other_scale.z});
    check(is_compound_hull_of_every_piece(*asset, made.data(), made.size(), other_scale),
          "a compound made at another scale holds each piece's hull at that scale");

    check(box3d::find_compound_piece_hulls(asset->hull_bytes.data(), asset->hull_bytes.size(), 40).empty(),
          "bytes that hold no compound give no hulls");
}

/// Whether part @p i of @p asset's GI parts holds its halves' pieces, the lower half's first.
auto holds_its_halves(const destructible& asset, std::size_t i) -> bool
{
    const auto& part = asset.gi_parts[i];
    if(part.first_child <= i || part.first_child + 1 >= asset.gi_parts.size())
    {
        return false;
    }
    const auto& lower = asset.gi_parts[part.first_child];
    const auto& upper = asset.gi_parts[part.first_child + 1];
    return lower.first == part.first && upper.first == lower.first + lower.count &&
           lower.count + upper.count == part.count;
}

/// Whether @p asset's GI parts make a tree per chunk, the chunks' parts first, each split part holding its halves'
/// pieces, every part inside one chunk, and the parts not split holding every piece once, each no wider than
/// fracture::GI_PART_SIZE unless it is one piece.
auto are_gi_parts_well_formed(const destructible& asset) -> bool
{
    std::vector<std::uint32_t> chunk_of(asset.pieces.size(), 0);
    std::vector<std::uint32_t> listed_count(asset.pieces.size(), 0);
    for(std::uint32_t c = 0; c < asset.chunks.size(); ++c)
    {
        const auto& item = asset.chunks[c];
        std::fill_n(chunk_of.begin() + item.first_piece, item.piece_count, c);
    }
    const auto& submeshes = asset.gi_mesh_data.submeshes;
    if(submeshes.size() != asset.gi_parts.size())
    {
        return false;
    }
    const auto& pieces = asset.gi_part_pieces;
    if(asset.gi_parts.size() < asset.chunks.size() || pieces.size() != asset.pieces.size())
    {
        return false;
    }
    for(std::size_t i = 0; i < asset.gi_parts.size(); ++i)
    {
        const auto& part = asset.gi_parts[i];
        if(part.count == 0 || part.first + part.count > pieces.size() || submeshes[i].skinned)
        {
            return false;
        }
        for(std::uint32_t k = part.first; k < part.first + part.count; ++k)
        {
            if(pieces[k] >= asset.pieces.size() || chunk_of[pieces[k]] != chunk_of[pieces[part.first]] ||
               (i < asset.chunks.size() && chunk_of[pieces[k]] != i))
            {
                return false;
            }
        }
        if(part.first_child != UINT32_MAX)
        {
            if(!holds_its_halves(asset, i))
            {
                return false;
            }
            continue;
        }
        for(std::uint32_t k = part.first; k < part.first + part.count; ++k)
        {
            ++listed_count[pieces[k]];
        }
        const math::vec3 size = submeshes[i].bbox.get_dimensions();
        const float widest = std::max({size.x, size.y, size.z});
        if(part.count > 1 && widest > fracture::GI_PART_SIZE + 1e-4f)
        {
            return false;
        }
    }
    return std::all_of(listed_count.begin(),
                       listed_count.end(),
                       [](std::uint32_t count)
                       {
                           return count == 1;
                       });
}

void test_gi_parts_cover_the_pieces()
{
    // Pieces about 15 cm across, so a GI part holds several.
    auto cube = make_box(math::vec3(-0.5f), math::vec3(0.5f));
    destructible_recipe recipe;
    recipe.piece_count = 300;
    recipe.chunk_count = 3;
    const auto cut = fracture::cut_mesh(cube, recipe);
    std::string error;
    auto plain = std::make_shared<destructible>();
    plain->recipe = recipe;
    require(fracture::build_destructible(cut, cube, {}, *plain, error), "the cut builds a destructible: " + error);
    check(plain->gi_parts.empty() && plain->gi_mesh_data.submeshes.empty(),
          "a model without a distance field gives no GI parts");

    cube.gi_voxel_size = 0.05f;
    auto asset = std::make_shared<destructible>();
    asset->recipe = recipe;
    require(fracture::build_destructible(cut, cube, {}, *asset, error), "the cut builds a destructible: " + error);
    const std::size_t smallest = asset->get_smallest_gi_part_count();
    require(smallest > 0 && smallest < fracture::MAX_GI_PARTS,
            "a model with a distance field gives GI parts, fewer than the most an object gets");
    check(are_gi_parts_well_formed(*asset),
          "the GI parts make a tree per chunk whose smallest parts hold every piece once, inside one chunk and no "
          "wider than a GI part unless one piece");
    check(smallest < asset->pieces.size(), "small pieces share a GI part");
    check_eq(asset->gi_parts.size(), smallest * 2 - asset->chunks.size(), "every split part keeps a surface of its own");
    check_eq(asset->gi_mesh_data.triangle_data.size(),
             asset->pieces_mesh_data.triangle_data.size(),
             "the GI parts mesh holds each triangle of the pieces once: a split part spans its halves'");
    const auto& gi = asset->gi_mesh_data;
    bool every_part_baked = gi.submesh_sdfs.size() == asset->gi_parts.size() &&
                            gi.submesh_cards.size() == asset->gi_parts.size();
    for(std::size_t i = 0; every_part_baked && i < asset->gi_parts.size(); ++i)
    {
        every_part_baked = gi.submesh_sdfs[i].is_sampleable() && !gi.submesh_cards[i].cards.empty();
    }
    check(every_part_baked, "every GI part has a distance field and cards");
    check(std::all_of(gi.submesh_sdfs.begin(),
                      gi.submesh_sdfs.end(),
                      [&](const mesh_sdf& field)
                      {
                          return field.voxel_size >= cube.gi_voxel_size * 0.99f;
                      }),
          "no GI part bakes finer than the model's own field");
    bool resolution_follows_size = true;
    for(std::size_t i = 0; i < gi.submeshes.size(); ++i)
    {
        const math::vec3 size = gi.submeshes[i].bbox.get_dimensions();
        const float widest = std::max({size.x, size.y, size.z});
        const float thinnest = std::min({size.x, size.y, size.z});
        const float wanted = std::max(std::min(widest / fracture::GI_PART_RESOLUTION,
                                               thinnest / fracture::GI_PART_THICKNESS_VOXELS),
                                      cube.gi_voxel_size);
        const float voxel = gi.submesh_sdfs[i].voxel_size;
        resolution_follows_size = resolution_follows_size && voxel >= wanted * 0.99f && voxel <= wanted * 1.01f;
    }
    check(resolution_follows_size,
          "a GI part's field resolves its longest side in a few voxels, its thinnest in at least a few, and no finer "
          "than the model's field");
    check(std::all_of(gi.submeshes.begin(),
                      gi.submeshes.end(),
                      [&](const mesh::submesh& item)
                      {
                          return item.data_group_id <= asset->interior_slot;
                      }),
          "every GI part takes a material slot of the pieces");
    check(std::none_of(gi.submesh_cards.begin(),
                       gi.submesh_cards.end(),
                       [](const gi_mesh_cards& cards)
                       {
                           return cards.is_mostly_two_sided;
                       }),
          "a model whose cards are one-sided gives its GI parts one-sided cards");

    const auto path = temp_path("gi.destructible.asset").string();
    save_to_file_bin(path, asset);
    auto loaded = std::make_shared<destructible>();
    require(load_from_file_bin(path, loaded), "the compiled destructible loads");
    check_eq(loaded->gi_parts.size(), asset->gi_parts.size(), "the GI parts load");
    require(loaded->prepare_gi_mesh(false), "the GI mesh loads");
    check_eq(loaded->gi_mesh->get_sdf_count(), std::uint32_t(asset->gi_parts.size()), "the GI mesh keeps every field");
    check(!loaded->gi_mesh_uid.is_nil(), "the GI mesh has an id for GI to keep its fields by");
}

void test_gi_parts_are_baked_at_the_cut_scale()
{
    auto cube = make_box(math::vec3(-0.5f), math::vec3(0.5f));
    cube.gi_voxel_size = 0.02f;
    cube.gi_two_sided_slots = {true};
    destructible_recipe recipe;
    recipe.piece_count = 24;
    recipe.cut_scale = {4.0f, 3.0f, 0.3f};
    auto asset = std::make_shared<destructible>();
    asset->recipe = recipe;
    std::string error;
    require(fracture::build_destructible(fracture::cut_mesh(cube, recipe), cube, {}, *asset, error),
            "the cut builds a destructible: " + error);
    require(!asset->gi_parts.empty(), "a stretched model gives GI parts");
    const math::vec3 size = asset->gi_mesh_data.bbox.get_dimensions();
    check(math::all(math::epsilonEqual(size, math::vec3(4.0f, 3.0f, 0.3f), 1e-3f)),
          "the GI parts mesh is the object stretched by the cut scale");
    check(std::all_of(asset->gi_mesh_data.submesh_sdfs.begin(),
                      asset->gi_mesh_data.submesh_sdfs.end(),
                      [](const mesh_sdf& field)
                      {
                          return field.voxel_size >= 4.0f * 0.02f * 0.99f;
                      }),
          "a stretched part bakes no finer than the model's field along its most stretched axis");
    check(std::all_of(asset->gi_mesh_data.submesh_cards.begin(),
                      asset->gi_mesh_data.submesh_cards.end(),
                      [](const gi_mesh_cards& cards)
                      {
                          return cards.is_mostly_two_sided;
                      }),
          "the GI parts' cards are two-sided when the model's are, the faces the cut opened showing its material too");
}

void test_scaled_recipe_keeps_its_layout()
{
    destructible_recipe recipe;
    recipe.piece_count = 40;
    recipe.radial_rings = 6;
    recipe.radial_sectors = 16;
    recipe.slice_count = 12;
    recipe.brick_size = math::vec3(0.4f, 0.2f, 0.3f);
    bool whole_share_keeps_all = true;
    for(const auto pattern : ALL_PATTERNS)
    {
        recipe.pattern = pattern;
        const auto same = fracture::scale_piece_count(recipe, 1.0f);
        whole_share_keeps_all = whole_share_keeps_all && same.piece_count == recipe.piece_count &&
                                same.radial_rings == recipe.radial_rings && same.radial_sectors == recipe.radial_sectors &&
                                same.slice_count == recipe.slice_count && same.brick_size == recipe.brick_size;
    }
    check(whole_share_keeps_all, "a share of 1 keeps every count of every pattern");

    recipe.pattern = fracture_pattern::uniform;
    check_eq(fracture::scale_piece_count(recipe, 0.25f).piece_count, 10u, "uniform: a quarter of the pieces");
    recipe.pattern = fracture_pattern::radial;
    const auto radial = fracture::scale_piece_count(recipe, 0.25f);
    check(radial.radial_rings == 3 && radial.radial_sectors == 8,
          "radial: half the rings and half the sectors make a quarter of the pieces");
    check(fracture::scale_piece_count(recipe, 0.0f).radial_sectors == 3, "radial: never fewer than three sectors");
    recipe.pattern = fracture_pattern::slices;
    check_eq(fracture::scale_piece_count(recipe, 0.5f).slice_count, 6u, "slices: half the slabs");
    recipe.pattern = fracture_pattern::bricks;
    const auto bricks = fracture::scale_piece_count(recipe, 0.25f);
    check(math::all(math::epsilonEqual(bricks.brick_size, math::vec3(0.8f, 0.4f, 0.3f), 1e-5f)),
          "bricks: twice as long and twice as tall, as deep as before");
    check(fracture::scale_piece_count(recipe, 2.0f).brick_size == recipe.brick_size, "a share above 1 adds no pieces");
}

void test_cut_within_a_piece_limit()
{
    const auto cube = make_box(math::vec3(-1.0f), math::vec3(1.0f));
    destructible_recipe recipe;
    recipe.piece_count = 120;
    recipe.radial_rings = 6;
    recipe.radial_sectors = 16;
    recipe.slice_count = 60;
    recipe.brick_size = math::vec3(0.2f, 0.2f, 1.2f);
    constexpr std::uint32_t limit = 30;
    for(const auto pattern : ALL_PATTERNS)
    {
        recipe.pattern = pattern;
        const auto what = "pattern " + std::to_string(int(pattern));
        const auto full = fracture::cut_mesh(cube, recipe);
        require(full.pieces.size() > limit, what + ": the recipe cuts more pieces than the limit");
        const auto within = fracture::cut_mesh_within(cube, recipe, limit);
        check_well_formed(within, 8.0f, what + " within the limit");
        check(within.pieces.size() <= limit && within.pieces.size() > limit / 4,
              what + ": cut again into no more than the limit and not far fewer: " +
                  std::to_string(within.pieces.size()) + " of " + std::to_string(full.pieces.size()));
        check(within.warnings.empty(), what + ": a recipe that can cut that few gives no warning");
        check_eq(fracture::cut_mesh_within(cube, recipe, 0).pieces.size(), full.pieces.size(),
                 what + ": no limit keeps the recipe's pieces");
    }

    // A floor slab one brick tall: its bricks grow across both horizontal sides, so the first cut again fits.
    const auto slab = make_box(math::vec3(-3.0f, -0.1f, -3.0f), math::vec3(3.0f, 0.1f, 3.0f));
    destructible_recipe bricks;
    bricks.pattern = fracture_pattern::bricks;
    bricks.brick_size = math::vec3(0.4f, 0.2f, 0.2f);
    const auto spread = fracture::scale_piece_count(bricks, 0.25f, math::vec3(6.0f, 0.2f, 6.0f));
    check(spread.brick_size.y == bricks.brick_size.y && spread.brick_size.x > bricks.brick_size.x * 1.9f &&
              spread.brick_size.z > bricks.brick_size.z * 1.9f,
          "a slab's bricks grow along its length and depth, not its one-brick height");
    const auto slab_full = fracture::cut_mesh(slab, bricks);
    const auto slab_within = fracture::cut_mesh_within(slab, bricks, 100);
    check(slab_full.pieces.size() > 300 && slab_within.pieces.size() <= 100 && slab_within.pieces.size() > 25 &&
              slab_within.warnings.empty(),
          "a slab of bricks is cut within the limit: " + std::to_string(slab_within.pieces.size()) + " of " +
              std::to_string(slab_full.pieces.size()));

    // Every chunk keeps a piece, so a limit below the chunks cannot be met.
    recipe.pattern = fracture_pattern::uniform;
    recipe.piece_count = 40;
    recipe.chunk_count = 6;
    const auto over = fracture::cut_mesh_within(cube, recipe, 2);
    check(over.pieces.size() > 2 && over.pieces.size() < 40, "a limit the recipe cannot meet still cuts its fewest pieces");
    check(!over.warnings.empty() && over.warnings.back().find("at most 2 pieces") != std::string::npos,
          "and says the build's limit was not met");
}

void run_destruction_fracture_suite(rtti::context& /*ctx*/)
{
    RUN_CASE(test_cube_by_every_pattern());
    RUN_CASE(test_cut_for_scale());
    RUN_CASE(test_clockwise_source());
    RUN_CASE(test_same_recipe_same_pieces());
    RUN_CASE(test_open_mesh());
    RUN_CASE(test_concave_islands());
    RUN_CASE(test_small_pieces_join());
    RUN_CASE(test_radial_through_panel());
    RUN_CASE(test_bricks_follow_size());
    RUN_CASE(test_chunks_group_pieces());
    RUN_CASE(test_sphere());
    RUN_CASE(test_torus_caps_with_holes());
    RUN_CASE(test_large_mesh_cost());
    RUN_CASE(test_compiled_destructible());
    RUN_CASE(test_compound_holds_each_piece_hull_at_its_scale());
    RUN_CASE(test_chunk_hulls_stay_close_to_their_pieces());
    RUN_CASE(test_gi_parts_cover_the_pieces());
    RUN_CASE(test_gi_parts_are_baked_at_the_cut_scale());
    RUN_CASE(test_scaled_recipe_keeps_its_layout());
    RUN_CASE(test_cut_within_a_piece_limit());
}

} // namespace

REGISTER_TEST_SUITE("destruction fracture", run_destruction_fracture_suite)
