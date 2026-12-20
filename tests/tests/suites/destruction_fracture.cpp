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
 *     group the pieces.
 */

#include "../tests.h"
#include "destruction_test_meshes.h"

#include <asset_compiler/fracture/destructible_build.h>
#include <asset_compiler/fracture/fracture.h>
#include <engine/meta/physics/destructible.hpp>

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
    const std::array<fracture_pattern, 5> patterns{fracture_pattern::uniform,
                                                   fracture_pattern::clustered,
                                                   fracture_pattern::radial,
                                                   fracture_pattern::slices,
                                                   fracture_pattern::bricks};
    for(const auto pattern : patterns)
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
}

} // namespace

REGISTER_TEST_SUITE("destruction fracture", run_destruction_fracture_suite)
