/*
 * Validation suite for terrains: the layout, the bake, the queries, the collision cook, the file and the renderer's
 * quadtree selection.
 *
 * Runs inside the unravel-tests runner:
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite terrain
 *
 * What it pins:
 *   - a layout snaps to its allowed values, stores heights in 16-bit steps over its range, and its height atlas holds
 *     every level it lists;
 *   - a bake is a function of its input: the same input bakes the same bytes and key, a changed one another key;
 *   - neighbouring tiles agree on their shared samples at every level of the atlas, and on the borders they keep of
 *     each other: the seams the renderer and the physics draw match;
 *   - node bounds hold every sample of their node;
 *   - a heightmap sets the heights it covers, sampled between pixels;
 *   - height queries and rays follow the triangles the physics uses, and holes let them through;
 *   - the Box3D cook stores the same heights and marks the holes;
 *   - a bake survives its file;
 *   - the quadtree selection covers every quad of the terrain once, and neighbouring patches are at most one level
 *     apart (CDLOD's crack-free condition);
 *   - the modifiers of a scene go to the terrain under them, in their Order, and their settings change the request;
 *   - a sphere dropped on the colliders of each physics backend rests on the surface the queries give, and falls
 *     through a hole on the backend that cuts holes.
 */

#include "../tests.h"

#include <engine/assets/asset_manager.h>
#include <engine/ecs/components/transform_component.h>
#include <engine/ecs/ecs.h>
#include <engine/ecs/scene.h>
#include <engine/physics/backend/physics_backend.h>
#include <engine/physics/ecs/components/physics_component.h>
#include <engine/terrain/ecs/components/terrain_component.h>
#include <engine/terrain/terrain_bake.h>
#include <engine/terrain/terrain_gi.h>
#include <engine/terrain/terrain_modifiers.h>
#include <engine/terrain/terrain_renderer.h>
#include <engine/meta/ecs/components/terrain_component.hpp>
#include <engine/threading/threader.h>
#include <serialization/associative_archive.h>

#include <box3d/box3d.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace unravel;
using namespace unravel::test;

namespace
{

/// A grey image of @p width by @p height whose value is @p value(x, y) (pixels, row 0 at the far edge).
template<typename F>
auto make_image(uint32_t width, uint32_t height, F value) -> std::shared_ptr<const terrain_image>
{
    auto image = std::make_shared<terrain_image>();
    image->width = width;
    image->height = height;
    image->values.resize(size_t(width) * height);
    for(uint32_t y = 0; y < height; ++y)
    {
        for(uint32_t x = 0; x < width; ++x)
        {
            image->values[size_t(y) * width + x] = value(x, y);
        }
    }
    image->key = uint64_t(width) * 31u + height;
    for(float v : image->values)
    {
        image->key = image->key * 1099511628211ull + uint64_t(v * 65535.0f);
    }
    return image;
}

/// Heightmap settings: the image's 0 at @p offset, its 1 @p scale above, replacing what was there.
auto make_heights(float offset, float scale) -> terrain_heightmap_settings
{
    terrain_heightmap_settings settings;
    settings.height_offset = offset;
    settings.height_scale = scale;
    return settings;
}

/// Holes in a rectangle of the terrain's local x and z.
class test_hole_op final : public terrain_modifier_op
{
public:
    explicit test_hole_op(const terrain_area& area) : area_(area)
    {
    }

    auto get_area() const -> terrain_area override
    {
        return area_;
    }

    void apply(terrain_field& field) const override
    {
        // A quad is a hole when its first corner lies in the area.
        for(uint32_t z = 0; z + 1 < field.height; ++z)
        {
            for(uint32_t x = 0; x + 1 < field.width; ++x)
            {
                if(area_.contains(field.get_position(x, z)))
                {
                    field.holes[size_t(z) * (field.width - 1) + x] = 1;
                }
            }
        }
    }

    auto get_key() const -> uint64_t override
    {
        return 0x686f6c65u ^ uint64_t(area_.min.x * 1000.0f) ^ (uint64_t(area_.max.y * 1000.0f) << 20);
    }

private:
    terrain_area area_;
};

/// A small layout of 3 x 2 tiles of 64 quads, 1 m apart, heights from -10 to 50 m.
auto make_small_layout() -> terrain_layout
{
    terrain_layout layout;
    layout.sample_spacing = 1.0f;
    layout.tile_quads = 64;
    layout.tiles_x = 3;
    layout.tiles_z = 2;
    layout.height_min = -10.0f;
    layout.height_max = 50.0f;
    return layout;
}

/// Rolling hills over the whole terrain: a heightmap whose pixels follow a smooth function.
auto make_hills_input() -> terrain_bake_input
{
    terrain_bake_input input;
    input.layout = make_small_layout();
    const math::vec2 size = input.layout.get_size();
    auto image = make_image(97,
                            61,
                            [](uint32_t x, uint32_t y)
                            {
                                return 0.5f + 0.25f * std::sin(float(x) * 0.21f) * std::cos(float(y) * 0.17f) + 0.002f * float(x);
                            });
    terrain_area area;
    area.min = math::vec2(0.0f);
    area.max = size;
    input.modifiers.push_back(std::make_shared<terrain_heightmap_op>(image, area, make_heights(0.0f, 40.0f)));
    return input;
}

/// The hills shaped further by every height modifier: noise over all of it, a flattened pad and two stamps, all
/// crossing tile seams.
auto make_shaped_input() -> terrain_bake_input
{
    auto input = make_hills_input();
    terrain_area all;
    all.min = math::vec2(0.0f);
    all.max = input.layout.get_size();
    terrain_noise_settings noise;
    noise.amplitude = 3.0f;
    noise.wavelength = 12.0f;
    noise.seed = 7;
    input.modifiers.push_back(std::make_shared<terrain_noise_op>(all, noise));
    terrain_area pad;
    pad.min = math::vec2(50.0f, 50.0f);
    pad.max = math::vec2(80.0f, 80.0f);
    input.modifiers.push_back(std::make_shared<terrain_flatten_op>(pad, 12.0f, terrain_height_blend::replace, 6.0f));
    auto dome = make_image(9,
                           9,
                           [](uint32_t x, uint32_t y)
                           {
                               const float dx = float(x) - 4.0f;
                               const float dy = float(y) - 4.0f;
                               return std::max(0.0f, 1.0f - std::sqrt(dx * dx + dy * dy) / 4.0f);
                           });
    terrain_area stamp;
    stamp.min = math::vec2(120.0f, 40.0f);
    stamp.max = math::vec2(140.0f, 90.0f);
    auto raise = make_heights(10.0f, 20.0f);
    raise.blend = terrain_height_blend::max;
    raise.falloff = 3.0f;
    input.modifiers.push_back(std::make_shared<terrain_heightmap_op>(dome, stamp, raise));
    auto carve = make_heights(-5.0f, 15.0f);
    carve.blend = terrain_height_blend::add;
    stamp.min = math::vec2(60.0f, 0.0f);
    stamp.max = math::vec2(70.0f, 128.0f);
    input.modifiers.push_back(std::make_shared<terrain_heightmap_op>(dome, stamp, carve));
    return input;
}

/// A flat terrain at @p height over the small layout, with @p modifiers after it.
auto bake_flat_with(float height, std::vector<std::shared_ptr<terrain_modifier_op>> modifiers) -> std::shared_ptr<terrain_data>
{
    terrain_bake_input input;
    input.layout = make_small_layout();
    terrain_area all;
    all.min = math::vec2(0.0f);
    all.max = input.layout.get_size();
    input.modifiers.push_back(std::make_shared<terrain_flatten_op>(all, height, terrain_height_blend::replace, 0.0f));
    for(auto& modifier : modifiers)
    {
        input.modifiers.push_back(std::move(modifier));
    }
    return bake_terrain(input);
}

/// The height at terrain-local @p x, @p z of @p data: the sample there, decoded.
auto height_at(const terrain_data& data, uint32_t x, uint32_t z) -> float
{
    return data.layout.decode_height(data.get_sample(x, z));
}

void test_layer_tiling()
{
    std::printf("test_layer_tiling\n");
    terrain_layer plain;
    plain.size = 4.0f;
    terrain_layer tiled;
    tiled.size = 2.0f;
    tiled.rotation = 90.0f;
    tiled.break_up_tiling = true;
    tiled.far_size = 16.0f;
    tiled.far_distance = 200.0f;
    terrain_layer same_far;
    same_far.size = 8.0f;
    same_far.far_size = 8.0f;
    const auto params = make_terrain_layer_params({plain, tiled, same_far});
    check(params.size() == MAX_TERRAIN_LAYERS * 2, "two entries a layer");
    check_near(params[0].x, 0.25f, 1e-6f, "a layer repeats once in its size");
    check(params[0].w == 0.0f && params[1].z == 0.0f, "a plain layer reads once: no break up, no far size");
    check_near(params[1].x, 1.0f, 1e-6f, "unturned, the turn is the identity");
    check(params[2].w == 1.0f, "Break Up Tiling sets its flag");
    check_near(params[3].x, 0.0f, 1e-6f, "a quarter turn's cosine");
    check_near(params[3].y, 1.0f, 1e-6f, "and its sine");
    check_near(params[3].z, 1.0f / 16.0f, 1e-6f, "far away it repeats once in its far size");
    check_near(params[3].w, 200.0f, 1e-6f, "from its far distance");
    check(params[5].z == 0.0f, "a far size the same as the near one is left out, so the layer reads once");
    check(params[7].x == 1.0f && params[7].z == 0.0f, "the entries past the last layer are plain");
    check(is_read_twice(tiled) && !is_read_twice(plain) && !is_read_twice(same_far),
          "a layer reads twice when it breaks up its tiling or has a far size of its own");

    std::stringstream stream;
    {
        ser20::oarchive_associative_t archive(stream);
        try_save(archive, ser20::make_nvp("layer", tiled));
    }
    terrain_layer loaded;
    {
        ser20::iarchive_associative_t archive(stream);
        try_load(archive, ser20::make_nvp("layer", loaded));
    }
    check(loaded.rotation == 90.0f && loaded.break_up_tiling && loaded.far_size == 16.0f && loaded.far_distance == 200.0f,
          "a layer's tiling round-trips");
    std::stringstream old_stream(R"({"layer": {"name": "Grass", "size": 3.0, "roughness": 0.9, "normal_strength": 1.0}})");
    terrain_layer old_layer;
    {
        ser20::iarchive_associative_t archive(old_stream);
        check(try_load(archive, ser20::make_nvp("layer", old_layer)), "a layer saved before its tiling loads");
    }
    check(old_layer.size == 3.0f && old_layer.rotation == 0.0f && !old_layer.break_up_tiling && old_layer.far_size == 0.0f,
          "and tiles as it did");

    terrain_component terrain;
    terrain_layer odd;
    odd.rotation = 540.0f;
    odd.far_size = -3.0f;
    odd.far_distance = 0.0f;
    terrain.set_layers({odd});
    const auto& kept = terrain.get_layers().front();
    check(std::abs(std::abs(kept.rotation) - 180.0f) < 1e-3f && kept.far_size == 0.0f && kept.far_distance >= 1.0f,
          "a terrain keeps a layer's tiling in range");
}

void test_height_blends()
{
    // A constant image of 0.5 over (10..30, 10..30): 5 m above its offset of 0 with a scale of 10.
    auto half = make_image(2,
                           2,
                           [](uint32_t, uint32_t)
                           {
                               return 0.5f;
                           });
    terrain_area area;
    area.min = math::vec2(10.0f, 10.0f);
    area.max = math::vec2(30.0f, 30.0f);
    const auto bake = [&](terrain_height_blend blend, float ground)
    {
        auto settings = make_heights(0.0f, 10.0f);
        settings.blend = blend;
        return bake_flat_with(ground, {std::make_shared<terrain_heightmap_op>(half, area, settings)});
    };
    const float step = make_small_layout().get_height_step();
    const auto replace = bake(terrain_height_blend::replace, 2.0f);
    const auto add = bake(terrain_height_blend::add, 2.0f);
    const auto raise_low = bake(terrain_height_blend::max, 2.0f);
    const auto raise_high = bake(terrain_height_blend::max, 9.0f);
    const auto lower_high = bake(terrain_height_blend::min, 9.0f);
    require(replace && add && raise_low && raise_high && lower_high, "the blends bake");
    check_near(height_at(*replace, 20, 20), 5.0f, step, "Replace sets the image's heights");
    check_near(height_at(*add, 20, 20), 7.0f, step, "Add raises the ground by them");
    check_near(height_at(*raise_low, 20, 20), 5.0f, step, "Raise Only lifts lower ground to them");
    check_near(height_at(*raise_high, 20, 20), 9.0f, step, "and leaves higher ground");
    check_near(height_at(*lower_high, 20, 20), 5.0f, step, "Lower Only cuts higher ground to them");
    check_near(height_at(*add, 40, 20), 2.0f, step, "nothing changes outside the area");

    // A fade of 6 m: none at the edge, all 6 m in, between on the way.
    auto faded = make_heights(0.0f, 10.0f);
    faded.falloff = 6.0f;
    const auto fade = bake_flat_with(0.0f, {std::make_shared<terrain_heightmap_op>(half, area, faded)});
    require(fade != nullptr, "the faded heightmap bakes");
    check_near(height_at(*fade, 10, 20), 0.0f, step, "the fade starts at nothing on the edge");
    check_near(height_at(*fade, 16, 20), 5.0f, step, "and reaches all of it Falloff metres in");
    const float middle = height_at(*fade, 13, 20);
    check(middle > 1.0f && middle < 4.0f, "and is between them on the way");
}

void test_flatten_modes()
{
    terrain_area area;
    area.min = math::vec2(10.0f, 10.0f);
    area.max = math::vec2(30.0f, 30.0f);
    const float step = make_small_layout().get_height_step();
    const auto flatten = [&](float ground, terrain_height_blend blend)
    {
        return bake_flat_with(ground, {std::make_shared<terrain_flatten_op>(area, 6.0f, blend, 0.0f)});
    };
    const auto set = flatten(20.0f, terrain_height_blend::replace);
    const auto raised = flatten(2.0f, terrain_height_blend::max);
    const auto kept = flatten(20.0f, terrain_height_blend::max);
    const auto lowered = flatten(20.0f, terrain_height_blend::min);
    require(set && raised && kept && lowered, "the flattens bake");
    check_near(height_at(*set, 20, 20), 6.0f, step, "Flatten sets the ground to its height");
    check_near(height_at(*raised, 20, 20), 6.0f, step, "Raise Only lifts lower ground");
    check_near(height_at(*kept, 20, 20), 20.0f, step, "and leaves higher ground");
    check_near(height_at(*lowered, 20, 20), 6.0f, step, "Lower Only cuts higher ground");
}

void test_noise()
{
    terrain_noise_settings settings;
    settings.amplitude = 1.0f;
    settings.wavelength = 10.0f;
    settings.seed = 3;
    float lowest = 1.0f;
    float highest = -1.0f;
    bool repeats = true;
    for(int i = 0; i < 400; ++i)
    {
        const math::vec2 position(float(i % 20) * 3.7f, float(i / 20) * 2.9f);
        const float value = terrain_noise_op::sample(settings, position);
        repeats = repeats && value == terrain_noise_op::sample(settings, position);
        lowest = std::min(lowest, value);
        highest = std::max(highest, value);
    }
    check(repeats, "the noise is the same at a place every time");
    check(lowest >= -1.0f && highest <= 1.0f, "within its amplitude");
    check(highest - lowest > 0.5f, "and varies");
    auto other = settings;
    other.seed = 4;
    check(terrain_noise_op::sample(other, math::vec2(13.3f, 7.1f)) != terrain_noise_op::sample(settings, math::vec2(13.3f, 7.1f)),
          "another seed is another noise");
}

void test_hole_modifier()
{
    terrain_area area;
    area.min = math::vec2(70.0f, 10.0f);
    area.max = math::vec2(74.0f, 14.0f);
    const auto cut = bake_flat_with(1.0f, {std::make_shared<terrain_hole_op>(nullptr, area)});
    require(cut != nullptr, "the hole bakes");
    check(cut->is_hole(71, 11) && cut->is_hole(73, 13), "every quad whose centre is in the area is a hole");
    check(!cut->is_hole(74, 11) && !cut->is_hole(69, 11), "the quads beside it are not");
    auto mask = make_image(2,
                           1,
                           [](uint32_t x, uint32_t)
                           {
                               return x == 0 ? 1.0f : 0.0f;
                           });
    const auto masked = bake_flat_with(1.0f, {std::make_shared<terrain_hole_op>(mask, area)});
    require(masked != nullptr, "the masked hole bakes");
    check(masked->is_hole(70, 11) && !masked->is_hole(73, 11), "a mask cuts where it is white");
    check(!masked->get_tile(0, 0).has_holes() || masked->get_tile(1, 0).has_holes(), "in the tile under it");
}

void test_layout_snaps_and_stores_heights()
{
    terrain_layout layout;
    layout.tile_quads = 100;
    layout.tiles_x = 0;
    layout.sample_spacing = -1.0f;
    layout.height_min = 5.0f;
    layout.height_max = 5.0f;
    const terrain_layout snapped = layout.sanitized();
    check(snapped.is_valid(), "a sanitized layout is valid");
    check_eq(snapped.tile_quads, 64u, "tile quads round down to a power of two");
    check_eq(snapped.tiles_x, 1u, "at least one tile");
    check(snapped.height_max > snapped.height_min, "the height range is not empty");

    const terrain_layout sample_layout = make_small_layout();
    for(const float height : {-10.0f, 0.0f, 12.345f, 49.99f})
    {
        const float decoded = sample_layout.decode_height(sample_layout.encode_height(height));
        check_near(decoded, height, sample_layout.get_height_step(), "a height survives its 16-bit step: " + std::to_string(height));
    }
    check_eq(sample_layout.encode_height(-1000.0f), 0u, "heights below the range clamp to its bottom");
    check_eq(sample_layout.encode_height(1000.0f), terrain_layout::HEIGHT_STEPS, "heights above the range clamp to its top");

    // Every level fits the atlas, beside or below the others.
    for(uint32_t level = 0; level < sample_layout.get_atlas_level_count(); ++level)
    {
        const math::uvec2 origin = sample_layout.get_atlas_level_origin(level);
        const uint32_t extent = sample_layout.get_atlas_level_samples(level) + 2;
        check(origin.x + extent <= sample_layout.get_atlas_width() && origin.y + extent <= sample_layout.get_atlas_height(),
              "atlas level " + std::to_string(level) + " fits the atlas");
    }
}

void test_bake_is_deterministic()
{
    auto input = make_hills_input();
    const auto first = bake_terrain(input);
    const auto second = bake_terrain(input, false);
    require(first && second && first->is_complete() && second->is_complete(), "both bakes are complete");
    check(first->key == second->key, "the same input bakes the same key");
    bool same = true;
    for(size_t i = 0; i < first->tiles.size(); ++i)
    {
        same = same && first->tiles[i].atlas == second->tiles[i].atlas && first->tiles[i].node_bounds == second->tiles[i].node_bounds;
    }
    check(same, "parallel and serial bakes make the same bytes");

    auto changed = make_hills_input();
    changed.layout.height_max = 60.0f;
    check(compute_terrain_bake_key(changed) != first->key, "another height range is another key");
    changed = make_hills_input();
    changed.cook_box3d = false;
    check(compute_terrain_bake_key(changed) == first->key, "the physics that reads it does not change the key");
}

void test_tiles_agree_at_their_seams(const terrain_bake_input& input, const std::string& what)
{
    const auto data = bake_terrain(input);
    require(data && data->is_complete(), what + ": the bake is complete");
    const terrain_layout& layout = data->layout;
    const uint32_t width = layout.get_atlas_width();
    int mismatches = 0;
    for(uint32_t level = 0; level < layout.get_atlas_level_count(); ++level)
    {
        const math::uvec2 origin = layout.get_atlas_level_origin(level);
        const uint32_t samples = layout.get_atlas_level_samples(level);
        // The atlas sample of tile (tx, tz) at level index (i, j), border included (-1 .. samples).
        const auto at = [&](uint32_t tx, uint32_t tz, int32_t i, int32_t j)
        {
            return data->get_tile(tx, tz).atlas[size_t(int32_t(origin.y) + 1 + j) * width + size_t(int32_t(origin.x) + 1 + i)];
        };
        for(uint32_t tz = 0; tz < layout.tiles_z; ++tz)
        {
            for(uint32_t tx = 0; tx + 1 < layout.tiles_x; ++tx)
            {
                for(int32_t j = -1; j <= int32_t(samples); ++j)
                {
                    // The shared column, and the borders each keeps of the other's first interior column.
                    mismatches += at(tx, tz, int32_t(samples) - 1, j) != at(tx + 1, tz, 0, j) ? 1 : 0;
                    mismatches += at(tx, tz, int32_t(samples), j) != at(tx + 1, tz, 1, j) ? 1 : 0;
                    mismatches += at(tx, tz, int32_t(samples) - 2, j) != at(tx + 1, tz, -1, j) ? 1 : 0;
                }
            }
        }
        for(uint32_t tz = 0; tz + 1 < layout.tiles_z; ++tz)
        {
            for(uint32_t tx = 0; tx < layout.tiles_x; ++tx)
            {
                for(int32_t i = -1; i <= int32_t(samples); ++i)
                {
                    mismatches += at(tx, tz, i, int32_t(samples) - 1) != at(tx, tz + 1, i, 0) ? 1 : 0;
                    mismatches += at(tx, tz, i, int32_t(samples)) != at(tx, tz + 1, i, 1) ? 1 : 0;
                    mismatches += at(tx, tz, i, int32_t(samples) - 2) != at(tx, tz + 1, i, -1) ? 1 : 0;
                }
            }
        }
    }
    check_eq(size_t(mismatches), 0u, what + ": neighbouring tiles store the same numbers at their seams, every level");
}

void test_node_bounds_hold_their_samples()
{
    const auto data = bake_terrain(make_hills_input());
    require(data && data->is_complete(), "the bake is complete");
    const terrain_layout& layout = data->layout;
    int outside = 0;
    for(uint32_t tile = 0; tile < layout.get_tile_count(); ++tile)
    {
        const auto& source = data->tiles[tile];
        for(uint32_t level = 0; level < layout.get_node_level_count(); ++level)
        {
            const uint32_t quads = terrain_layout::MIN_PATCH_QUADS << level;
            const uint32_t per_edge = layout.get_nodes_per_edge(level);
            for(uint32_t nz = 0; nz < per_edge; ++nz)
            {
                for(uint32_t nx = 0; nx < per_edge; ++nx)
                {
                    const size_t node = layout.get_node_level_offset(level) + nz * per_edge + nx;
                    const uint16_t low = source.node_bounds[node * 2];
                    const uint16_t high = source.node_bounds[node * 2 + 1];
                    for(uint32_t z = nz * quads; z <= (nz + 1) * quads; ++z)
                    {
                        for(uint32_t x = nx * quads; x <= (nx + 1) * quads; ++x)
                        {
                            const uint16_t h = source.get_height(layout, x, z);
                            outside += (h < low || h > high) ? 1 : 0;
                        }
                    }
                }
            }
        }
    }
    check_eq(size_t(outside), 0u, "every sample lies within the bounds of each node that holds it");
}

void test_heightmap_sets_heights()
{
    terrain_bake_input input;
    input.layout = make_small_layout();
    // A ramp: 0 at the near edge (z = 0), 1 at the far one, over 20 m of the terrain.
    auto ramp = make_image(2,
                           11,
                           [](uint32_t, uint32_t y)
                           {
                               return 1.0f - float(y) / 10.0f;
                           });
    terrain_area area;
    area.min = math::vec2(10.0f, 10.0f);
    area.max = math::vec2(30.0f, 30.0f);
    input.modifiers.push_back(std::make_shared<terrain_heightmap_op>(ramp, area, make_heights(5.0f, 20.0f)));
    const auto data = bake_terrain(input);
    require(data && data->is_complete(), "the bake is complete");
    const float step = data->layout.get_height_step();
    check_near(*data->sample_height(math::vec2(20.0f, 10.0f)), 5.0f, step, "the image's black at Height Offset");
    check_near(*data->sample_height(math::vec2(20.0f, 30.0f)), 25.0f, step, "its white at Height Offset plus Height Scale");
    check_near(*data->sample_height(math::vec2(20.0f, 20.0f)), 15.0f, step * 2.0f, "between them, sampled between its pixels");
    check_near(*data->sample_height(math::vec2(50.0f, 50.0f)), 0.0f, step, "outside its area the terrain keeps its height");
}

void test_queries_follow_the_triangles()
{
    terrain_bake_input input;
    input.layout = make_small_layout();
    // One raised sample: the triangles around it slope, and the diagonal decides which ones a point is on.
    auto bump = make_image(3,
                           3,
                           [](uint32_t x, uint32_t y)
                           {
                               return x == 1 && y == 1 ? 1.0f : 0.0f;
                           });
    terrain_area area;
    area.min = math::vec2(9.0f, 9.0f);
    area.max = math::vec2(11.0f, 11.0f);
    input.modifiers.push_back(std::make_shared<terrain_heightmap_op>(bump, area, make_heights(0.0f, 10.0f)));
    const auto data = bake_terrain(input);
    require(data && data->is_complete(), "the bake is complete");
    const float step = data->layout.get_height_step();
    check_near(*data->sample_height(math::vec2(10.0f, 10.0f)), 10.0f, step, "the raised sample");
    // Cell (9, 9) splits from (10, 9) to (9, 10): its corner (10, 10) is on the far triangle only.
    check_near(*data->sample_height(math::vec2(9.75f, 9.75f)), 5.0f, step, "on the far triangle, halfway up its slope");
    check_near(*data->sample_height(math::vec2(9.25f, 9.25f)), 0.0f, step, "on the near triangle, which does not reach the sample");

    const auto hit = data->raycast(math::vec3(10.0f, 40.0f, 10.0f), math::vec3(0.0f, -1.0f, 0.0f), 100.0f);
    require(hit.has_value(), "a ray straight down hits");
    check_near(hit->position.y, 10.0f, step, "where the sample is");
    const auto slanted = data->raycast(math::vec3(-5.0f, 20.0f, 30.0f), math::normalize(math::vec3(1.0f, -0.5f, 0.2f)), 1000.0f);
    require(slanted.has_value(), "a slanted ray hits");
    check_near(slanted->position.y, *data->sample_height(math::vec2(slanted->position.x, slanted->position.z)), step * 4.0f, "on the surface");
    check(!data->raycast(math::vec3(10.0f, 40.0f, 10.0f), math::vec3(0.0f, 1.0f, 0.0f), 100.0f).has_value(), "a ray up misses");
    check(!data->sample_height(math::vec2(-1.0f, 5.0f)).has_value(), "no height outside the terrain");
}

void test_holes_let_queries_through()
{
    auto input = make_hills_input();
    terrain_area hole;
    hole.min = math::vec2(70.0f, 20.0f);
    hole.max = math::vec2(74.5f, 24.5f);
    input.modifiers.push_back(std::make_shared<test_hole_op>(hole));
    const auto data = bake_terrain(input);
    require(data && data->is_complete(), "the bake is complete");
    check(data->has_holes(), "the terrain has holes");
    check(data->is_hole(72, 22), "a quad inside the area is a hole");
    check(!data->is_hole(60, 22), "one outside is not");
    check(!data->sample_height(math::vec2(72.5f, 22.5f)).has_value(), "no height over a hole");
    check(!data->raycast(math::vec3(72.5f, 80.0f, 22.5f), math::vec3(0.0f, -1.0f, 0.0f), 200.0f).has_value(),
          "a ray falls through a hole");
    check(data->raycast(math::vec3(60.5f, 80.0f, 22.5f), math::vec3(0.0f, -1.0f, 0.0f), 200.0f).has_value(), "beside it a ray hits");
    // The hole straddles two tiles: each keeps its own part.
    check(data->get_tile(1, 0).has_holes() && !data->get_tile(0, 0).has_holes(), "only the tiles under the hole have holes");
}

void test_box3d_cook_matches()
{
    auto input = make_hills_input();
    terrain_area hole;
    hole.min = math::vec2(20.0f, 20.0f);
    hole.max = math::vec2(21.5f, 21.5f);
    input.modifiers.push_back(std::make_shared<test_hole_op>(hole));
    const auto data = bake_terrain(input);
    require(data && data->is_complete(), "the bake is complete");
    const terrain_layout& layout = data->layout;
    const auto& tile = data->get_tile(0, 0);
    require(tile.box3d_height_field.size() >= sizeof(b3HeightFieldData), "the tile has a cooked height field");
    const auto* field = reinterpret_cast<const b3HeightFieldData*>(tile.box3d_height_field.data());
    check(field->version == B3_HEIGHT_FIELD_VERSION && size_t(field->byteCount) == tile.box3d_height_field.size(), "it is whole");
    check_eq(size_t(field->columnCount), size_t(layout.tile_quads + 1), "one column per sample");
    const auto* heights = reinterpret_cast<const uint16_t*>(reinterpret_cast<const uint8_t*>(field) + field->heightsOffset);
    float worst = 0.0f;
    for(uint32_t z = 0; z <= layout.tile_quads; z += 7)
    {
        for(uint32_t x = 0; x <= layout.tile_quads; x += 5)
        {
            const float ours = layout.decode_height(tile.get_height(layout, x, z));
            const float theirs = field->minHeight + field->heightScale * float(heights[z * field->columnCount + x]);
            worst = std::max(worst, std::abs(ours - theirs));
        }
    }
    check(worst <= layout.get_height_step() * 1.01f, "Box3D stores the same heights, within a step");
    const auto* materials = reinterpret_cast<const uint8_t*>(field) + field->materialOffset;
    check(materials[20 * layout.tile_quads + 20] == B3_HEIGHT_FIELD_HOLE, "a hole quad is a Box3D hole");
    check(materials[30 * layout.tile_quads + 30] != B3_HEIGHT_FIELD_HOLE, "another quad is not");

    auto without = make_hills_input();
    without.modifiers.push_back(std::make_shared<test_hole_op>(hole));
    without.cook_box3d = false;
    const auto plain = bake_terrain(without);
    check(plain && plain->get_tile(0, 0).box3d_height_field.empty(), "no cook when the physics is not Box3D");
    if(plain)
    {
        terrain_contents box3d;
        terrain_contents other_physics;
        other_physics.box3d_height_fields = false;
        const auto cooked = match_terrain_contents(plain, box3d);
        check(cooked != plain && cooked->get_tile(0, 0).box3d_height_field == tile.box3d_height_field,
              "a deploy for Box3D cooks the same height fields the bake does");
        check(match_terrain_contents(cooked, box3d) == cooked, "data that matches is shared, not copied");
        check(match_terrain_contents(cooked, other_physics)->get_tile(0, 0).box3d_height_field.empty(),
              "a deploy for another physics ships none");
        check(cooked->get_tile(0, 0).gi != nullptr, "a bake carries the tile's GI representation");
        terrain_contents no_gi;
        no_gi.gi = false;
        const auto without_gi = match_terrain_contents(cooked, no_gi);
        check(without_gi != cooked && without_gi->get_tile(0, 0).gi == nullptr &&
                  without_gi->get_tile(0, 0).box3d_height_field == cooked->get_tile(0, 0).box3d_height_field,
              "a deploy for a profile without GI ships no GI data and keeps the collision");
        check(match_terrain_contents(without_gi, box3d) == without_gi, "GI left out stays out: it is never baked back");
    }
}

void test_bake_survives_its_file()
{
    auto input = make_hills_input();
    terrain_area hole;
    hole.min = math::vec2(5.0f, 5.0f);
    hole.max = math::vec2(6.5f, 6.5f);
    input.modifiers.push_back(std::make_shared<test_hole_op>(hole));
    terrain_area painted;
    painted.min = math::vec2(10.0f, 10.0f);
    painted.max = math::vec2(30.0f, 30.0f);
    terrain_paint_settings paint;
    paint.layer = 2;
    input.modifiers.push_back(std::make_shared<terrain_paint_op>(nullptr, painted, paint));
    const auto data = bake_terrain(input);
    require(data && data->is_complete(), "the bake is complete");
    check(!data->get_tile(0, 0).control.empty(), "a painted tile keeps its control map");
    const fs::path path = fs::resolve_protocol("app:/terrain_test/bake.tdata");
    require(save_terrain_data(path, *data), "the bake is written");
    const auto loaded = load_terrain_data(path);
    require(loaded != nullptr, "the bake is read back");
    check(loaded->key == data->key && loaded->layout == data->layout, "with its key and layout");
    bool same = loaded->tiles.size() == data->tiles.size();
    for(size_t i = 0; same && i < data->tiles.size(); ++i)
    {
        const auto& a = loaded->tiles[i];
        const auto& b = data->tiles[i];
        same = a.atlas == b.atlas && a.node_bounds == b.node_bounds && a.holes == b.holes &&
               a.box3d_height_field == b.box3d_height_field && a.control == b.control;
    }
    check(same, "and every tile's bytes");
    check(load_terrain_data(fs::resolve_protocol("app:/terrain_test/missing.tdata")) == nullptr, "a missing file reads as none");
}

/// Checks the selection of @p draw from @p camera covers every quad once and keeps neighbours within a level.
void check_selection(const terrain_draw& draw, const std::string& where)
{
    const terrain_layout& layout = draw.data->layout;
    const uint32_t quads_x = layout.tiles_x * layout.tile_quads;
    const uint32_t quads_z = layout.tiles_z * layout.tile_quads;
    std::vector<int> cover(size_t(quads_x) * quads_z, 0);
    std::vector<int> level(size_t(quads_x) * quads_z, -1);
    for(const auto& patch : draw.patches)
    {
        const uint32_t x0 = (patch.tile % layout.tiles_x) * layout.tile_quads + patch.first_x;
        const uint32_t z0 = (patch.tile / layout.tiles_x) * layout.tile_quads + patch.first_z;
        const uint32_t extent = patch.grid_quads << patch.level;
        for(uint32_t z = z0; z < z0 + extent; ++z)
        {
            for(uint32_t x = x0; x < x0 + extent; ++x)
            {
                cover[size_t(z) * quads_x + x]++;
                level[size_t(z) * quads_x + x] = int(patch.level);
            }
        }
    }
    size_t uncovered = 0;
    size_t doubled = 0;
    size_t jumps = 0;
    for(uint32_t z = 0; z < quads_z; ++z)
    {
        for(uint32_t x = 0; x < quads_x; ++x)
        {
            const int count = cover[size_t(z) * quads_x + x];
            uncovered += count == 0 ? 1 : 0;
            doubled += count > 1 ? 1 : 0;
            const int here = level[size_t(z) * quads_x + x];
            if(x + 1 < quads_x)
            {
                jumps += std::abs(here - level[size_t(z) * quads_x + x + 1]) > 1 ? 1 : 0;
            }
            if(z + 1 < quads_z)
            {
                jumps += std::abs(here - level[size_t(z + 1) * quads_x + x]) > 1 ? 1 : 0;
            }
        }
    }
    check_eq(uncovered, 0u, where + ": every quad is drawn");
    check_eq(doubled, 0u, where + ": no quad is drawn twice");
    check_eq(jumps, 0u, where + ": neighbouring patches are at most one level apart");
}

/// The base layer, overlay layer and blend of control value @p value.
struct control_parts
{
    uint32_t base = 0;
    uint32_t overlay = 0;
    uint32_t blend = 0;
};

auto split_control(uint32_t value) -> control_parts
{
    return {value & 0xffu, (value >> 8u) & 0xffu, (value >> 16u) & 0xffu};
}

void test_paint_makes_the_control_map()
{
    terrain_bake_input input;
    input.layout = make_small_layout();
    // Layer 1 over a square with a 4 m fade, then layer 3 at half strength over part of it.
    terrain_area first;
    first.min = math::vec2(70.0f, 10.0f);
    first.max = math::vec2(110.0f, 50.0f);
    terrain_paint_settings rock;
    rock.layer = 1;
    rock.falloff = 4.0f;
    input.modifiers.push_back(std::make_shared<terrain_paint_op>(nullptr, first, rock));
    terrain_area second;
    second.min = math::vec2(90.0f, 30.0f);
    second.max = math::vec2(120.0f, 60.0f);
    terrain_paint_settings moss;
    moss.layer = 3;
    moss.strength = 0.5f;
    input.modifiers.push_back(std::make_shared<terrain_paint_op>(nullptr, second, moss));
    const auto data = bake_terrain(input);
    require(data && data->is_complete(), "the painted bake is complete");
    const terrain_layout& layout = data->layout;
    const auto at = [&](uint32_t x, uint32_t z)
    {
        const auto& tile = data->get_tile(x / layout.tile_quads, z / layout.tile_quads);
        return split_control(tile.get_control(layout, x % layout.tile_quads, z % layout.tile_quads));
    };
    check(data->get_tile(0, 1).control.empty(), "a tile nothing paints keeps no control map");
    const auto plain = at(10, 10);
    check(plain.base == 0 && plain.blend == 0, "where nothing paints, the first layer");
    const auto covered = at(80, 20);
    check(covered.base == 1 && covered.blend == 0, "full strength covers the layers below");
    // 3 m into the 4 m fade (smoothed: 0.84 of the new layer): the new layer over the old.
    const auto edge = at(73, 20);
    check(edge.base == 1 && edge.overlay == 0 && edge.blend > 30 && edge.blend < 50, "the fade mixes the new layer with the old");
    const auto shared = at(100, 40);
    check(shared.base == 1 && shared.overlay == 3 && std::abs(int(shared.blend) - 128) <= 1,
          "half of a second layer over the first: the two most painted, half and half");

    // The physics reads the layer painted most over each quad.
    const auto quad_layer = [&](uint32_t x, uint32_t z)
    {
        const auto& tile = data->get_tile(x / layout.tile_quads, z / layout.tile_quads);
        return tile.get_quad_layer(layout, x % layout.tile_quads, z % layout.tile_quads);
    };
    check(quad_layer(10, 10) == 0 && quad_layer(80, 20) == 1, "a quad's layer is the one painted most over it");
    const auto at_metres = [&](uint32_t x, uint32_t z)
    {
        return math::vec2((float(x) + 0.5f) * layout.sample_spacing, (float(z) + 0.5f) * layout.sample_spacing);
    };
    check(data->sample_layer(at_metres(80, 20)) == hpp::optional<uint32_t>(1u) &&
              data->sample_layer(at_metres(10, 10)) == hpp::optional<uint32_t>(0u),
          "a point's layer is its quad's");
    check(!data->sample_layer(math::vec2(-1.0f, 5.0f)).has_value(), "no layer outside the terrain");
    // The cover of a layer: whole where it is painted fully, shared where two meet, none where it is not painted.
    check(std::abs(data->sample_layer_weight(at_metres(80, 20), 1) - 1.0f) < 0.01f && data->sample_layer_weight(at_metres(80, 20), 0) < 0.01f,
          "a layer painted fully covers the ground alone");
    check(std::abs(data->sample_layer_weight(at_metres(10, 10), 0) - 1.0f) < 0.01f, "the first layer covers ground nothing paints");
    const float half_one = data->sample_layer_weight(math::vec2(100.0f, 40.0f), 1);
    const float half_three = data->sample_layer_weight(math::vec2(100.0f, 40.0f), 3);
    check(std::abs(half_one - 0.5f) < 0.05f && std::abs(half_three - 0.5f) < 0.05f, "two layers half and half share the ground");
    check(data->sample_layer_weight(math::vec2(-1.0f, 5.0f), 0) == 0.0f, "nothing covers the ground outside the terrain");
    check(data->get_tile(0, 1).get_main_layer(layout) == 0, "a tile nothing paints is the first layer's");
    const uint32_t tile_x = 80 / layout.tile_quads;
    const uint32_t tile_z = 20 / layout.tile_quads;
    const auto& painted_tile = data->get_tile(tile_x, tile_z);
    const auto cooked = cook_box3d_height_field(layout, painted_tile);
    if(cooked.size() >= sizeof(b3HeightFieldData))
    {
        const auto* field = reinterpret_cast<const b3HeightFieldData*>(cooked.data());
        const auto* materials = reinterpret_cast<const uint8_t*>(field) + field->materialOffset;
        const uint32_t qx = 80 % layout.tile_quads;
        const uint32_t qz = 20 % layout.tile_quads;
        check(materials[qz * layout.tile_quads + qx] == 1, "a Box3D cell's material is the layer painted most over it");
    }
    else
    {
        check(false, "the painted tile cooks a Box3D height field");
    }
    physical_terrain surfaces;
    surfaces.material.friction = 0.5f;
    surfaces.layer_materials.resize(2);
    surfaces.layer_materials[1].friction = 0.1f;
    check(surfaces.get_layer_material(1).friction == 0.1f && surfaces.get_layer_material(7).friction == 0.5f,
          "a layer past the ones with a physics material has the terrain's");
}

void test_rebake_matches_a_full_bake()
{
    // A wider layout, so a small change leaves tiles alone.
    auto before = make_shaped_input();
    before.layout.tiles_x = 6;
    before.layout.tiles_z = 4;
    const auto first = bake_terrain(before);
    require(first != nullptr, "the first bake is made");
    // The pad moves: the tiles it left and the tiles it reaches change, the far ones do not.
    auto after = before;
    terrain_area pad;
    pad.min = math::vec2(60.0f, 55.0f);
    pad.max = math::vec2(90.0f, 85.0f);
    after.modifiers[2] = std::make_shared<terrain_flatten_op>(pad, 12.0f, terrain_height_blend::replace, 6.0f);
    const auto changed = find_changed_terrain_areas(before, after);
    require(changed.has_value() && changed->size() == 2, "the change is the pad where it was and where it is");
    const auto partial = rebake_terrain(after, first, *changed);
    const auto full = bake_terrain(after);
    require(partial && full, "both bakes are made");
    bool same = partial->key == full->key;
    size_t reused = 0;
    for(size_t i = 0; i < full->tiles.size(); ++i)
    {
        const auto& a = partial->tiles[i];
        const auto& b = full->tiles[i];
        same = same && a.atlas == b.atlas && a.node_bounds == b.node_bounds && a.holes == b.holes && a.control == b.control &&
               a.box3d_height_field == b.box3d_height_field;
        reused += first->tiles[i].atlas == b.atlas ? 1 : 0;
    }
    check(same, "baking again only the tiles a change reaches makes what a full bake makes");
    check(reused > 0, "the tiles far from it keep what they had");
    auto wider = after;
    wider.layout.tiles_x = 5;
    check(!find_changed_terrain_areas(after, wider).has_value(), "another layout changes everything");
}

void test_gi_representation()
{
    const auto data = bake_terrain(make_hills_input());
    require(data && data->is_complete(), "the bake is complete");
    const terrain_layout& layout = data->layout;
    bool every_tile = true;
    int wrong_sign = 0;
    float worst = 0.0f;
    for(uint32_t tile_z = 0; tile_z < layout.tiles_z; ++tile_z)
    {
        for(uint32_t tile_x = 0; tile_x < layout.tiles_x; ++tile_x)
        {
            const auto& gi = data->get_tile(tile_x, tile_z).gi;
            every_tile = every_tile && gi && gi->fields.size() == mesh_sdf::mip_count && gi->fields.front().is_sampleable() &&
                         !gi->cards.cards.empty();
            if(!gi || gi->fields.empty())
            {
                continue;
            }
            const auto& field = gi->fields.front();
            // Points a few voxels over and under the surface, inside the tile: the field's sign and its distance.
            for(int i = 1; i < 8; ++i)
            {
                const math::vec2 local(float(tile_x) * layout.get_tile_size() + float(i) * 7.3f,
                                       float(tile_z) * layout.get_tile_size() + float(i) * 5.1f);
                const float ground = data->sample_height(local).value_or(0.0f);
                for(const float offset : {-2.0f, 2.0f})
                {
                    const float distance = sample_mesh_sdf(field, math::vec3(local.x, ground + offset * field.voxel_size, local.y));
                    wrong_sign += (distance < 0.0f) != (offset < 0.0f) ? 1 : 0;
                    worst = std::max(worst, std::abs(std::abs(distance) - std::abs(offset) * field.voxel_size));
                }
            }
        }
    }
    // Beside a tile its field is never solid, where the neighbouring tile's ground falls away from the shared edge too.
    int solid_beside = 0;
    for(uint32_t tile = 0; tile < layout.get_tile_count(); ++tile)
    {
        const auto& gi = data->tiles[tile].gi;
        if(!gi || gi->fields.empty())
        {
            continue;
        }
        const auto& field = gi->fields.front();
        const float size = layout.get_tile_size();
        const float x0 = float(tile % layout.tiles_x) * size;
        const float z0 = float(tile / layout.tiles_x) * size;
        for(int i = 1; i < 12; ++i)
        {
            const float along = float(i) * size / 12.0f;
            for(const float reach : {1.5f, 3.0f})
            {
                const float out = reach * field.voxel_size;
                for(const math::vec2 beside : {math::vec2(x0 - out, z0 + along),
                                               math::vec2(x0 + size + out, z0 + along),
                                               math::vec2(x0 + along, z0 - out),
                                               math::vec2(x0 + along, z0 + size + out)})
                {
                    for(float y = field.bounds.min.y + field.voxel_size; y < field.bounds.max.y; y += field.voxel_size)
                    {
                        solid_beside += sample_mesh_sdf(field, math::vec3(beside.x, y, beside.y)) < 0.0f ? 1 : 0;
                    }
                }
            }
        }
    }
    check_eq(size_t(solid_beside), 0u, "beside its tile a field holds no solid: the ground there is the neighbour's");
    check(every_tile, "every tile bakes its fields, all three levels, and its cards");
    check_eq(size_t(wrong_sign), 0u, "the field is solid under the ground and open over it");
    check(worst < data->get_tile(0, 0).gi->fields.front().voxel_size * 2.0f,
          "and its distance follows the height over the ground within a voxel or two");

    const fs::path path = fs::resolve_protocol("app:/terrain_test/gi.tdata");
    require(save_terrain_data(path, *data), "the bake with its GI is written");
    const auto loaded = load_terrain_data(path);
    require(loaded != nullptr, "and read back");
    const auto& a = loaded->get_tile(1, 1).gi;
    const auto& b = data->get_tile(1, 1).gi;
    check(a && b && a->fields.size() == b->fields.size() && a->fields.front().brick_voxels == b->fields.front().brick_voxels &&
              a->fields.front().indirection == b->fields.front().indirection && a->cards.cards.size() == b->cards.cards.size() &&
              a->proxy.positions.size() == b->proxy.positions.size(),
          "its fields, cards and proxy survive the file");
}

/// Checks that the patches of @p draw meet without a crack: where a patch meets a coarser one, its vertices on the
/// shared edge have morphed all the way into the coarser level, and the coarser patch's have not begun to morph. The
/// quad edges where levels meet.
auto check_patch_edges(const terrain_draw& draw, const std::string& where) -> size_t
{
    const terrain_layout& layout = draw.data->layout;
    const uint32_t quads_x = layout.tiles_x * layout.tile_quads;
    const uint32_t quads_z = layout.tiles_z * layout.tile_quads;
    std::vector<int> level(size_t(quads_x) * quads_z, -1);
    for(const auto& patch : draw.patches)
    {
        const uint32_t x0 = (patch.tile % layout.tiles_x) * layout.tile_quads + patch.first_x;
        const uint32_t z0 = (patch.tile / layout.tiles_x) * layout.tile_quads + patch.first_z;
        const uint32_t extent = patch.grid_quads << patch.level;
        for(uint32_t z = z0; z < z0 + extent; ++z)
        {
            for(uint32_t x = x0; x < x0 + extent; ++x)
            {
                level[size_t(z) * quads_x + x] = int(patch.level);
            }
        }
    }
    size_t cracks = 0;
    size_t edges = 0;
    const auto check_edge = [&](int a, int b, const math::vec2& first, const math::vec2& second)
    {
        if(std::abs(a - b) != 1)
        {
            return;
        }
        ++edges;
        const auto fine = terrain_renderer::get_morph_band(draw, uint32_t(std::min(a, b)));
        const auto coarse = terrain_renderer::get_morph_band(draw, uint32_t(std::max(a, b)));
        for(const auto& point : {first, second})
        {
            const math::vec2 world(draw.origin.x + point.x * layout.sample_spacing, draw.origin.z + point.y * layout.sample_spacing);
            const float distance = terrain_renderer::get_lod_distance(draw, world);
            cracks += distance < fine.y || distance > coarse.x ? 1 : 0;
        }
    };
    for(uint32_t z = 0; z < quads_z; ++z)
    {
        for(uint32_t x = 0; x < quads_x; ++x)
        {
            const int here = level[size_t(z) * quads_x + x];
            if(x + 1 < quads_x)
            {
                check_edge(here, level[size_t(z) * quads_x + x + 1], math::vec2(float(x + 1), float(z)), math::vec2(float(x + 1), float(z + 1)));
            }
            if(z + 1 < quads_z)
            {
                check_edge(here, level[size_t(z + 1) * quads_x + x], math::vec2(float(x), float(z + 1)), math::vec2(float(x + 1), float(z + 1)));
            }
        }
    }
    check_eq(cracks, 0u, where + ": where levels meet, the finer has morphed into the coarser and the coarser not at all");
    return edges;
}

void test_patches_meet_on_cliffs()
{
    // A 300 m pad on flat ground: its faces are cliffs, far taller than a patch is wide.
    terrain_bake_input input;
    input.layout = make_small_layout();
    input.layout.tile_quads = 128;
    input.layout.height_max = 400.0f;
    terrain_area all;
    all.min = math::vec2(0.0f);
    all.max = input.layout.get_size();
    input.modifiers.push_back(std::make_shared<terrain_flatten_op>(all, 0.0f, terrain_height_blend::replace, 0.0f));
    terrain_area pad;
    pad.min = math::vec2(150.0f, 60.0f);
    pad.max = math::vec2(190.0f, 100.0f);
    input.modifiers.push_back(std::make_shared<terrain_flatten_op>(pad, 300.0f, terrain_height_blend::replace, 0.0f));
    const auto data = bake_terrain(input);
    require(data && data->is_complete(), "the cliffs bake");
    terrain_renderer renderer;
    size_t edges = 0;
    for(const uint32_t patch : {16u, 32u, 64u})
    {
        for(const float detail : {8.0f, 40.0f})
        {
            terrain_draw draw;
            draw.data = data;
            draw.settings.patch_quads = patch;
            draw.settings.detail_distance = detail;
            for(const math::vec3 camera : {math::vec3(195.0f, 2.0f, 80.0f),
                                           math::vec3(170.0f, 302.0f, 80.0f),
                                           math::vec3(120.0f, 30.0f, 140.0f),
                                           math::vec3(120.0f, 290.0f, 80.0f),
                                           math::vec3(-60.0f, 500.0f, 300.0f)})
            {
                renderer.select(draw, camera, nullptr);
                const std::string where = "patch " + std::to_string(patch) + ", detail " + std::to_string(int(detail)) +
                                          ", camera at " + std::to_string(int(camera.x)) + "," + std::to_string(int(camera.y)) +
                                          "," + std::to_string(int(camera.z));
                check_selection(draw, where);
                edges += check_patch_edges(draw, where);
            }
        }
    }
    check(edges > 0, "the cameras see levels meet");

    // A camera 290 m above the flat ground, 30 m from the pad's 300 m top: the top is as near as it is, not as far as
    // the ground under the camera is below.
    terrain_draw draw;
    draw.data = data;
    renderer.select(draw, math::vec3(120.0f, 290.0f, 80.0f), nullptr);
    const float to_top = terrain_renderer::get_lod_distance(draw, math::vec2(150.0f, 80.0f));
    check(to_top <= 30.5f, "a pad rising to a high camera is measured at its own distance, " + std::to_string(to_top) + " m");
    // Far from anything taller, a high camera's distances still count its height.
    renderer.select(draw, math::vec3(20.0f, 50.0f, 20.0f), nullptr);
    const float below = terrain_renderer::get_lod_distance(draw, math::vec2(20.0f, 20.0f));
    check(below >= 49.0f, "ground under a high camera is measured from its height, " + std::to_string(below) + " m");
}

void test_selection_covers_the_terrain_once()
{
    terrain_bake_input input;
    input.layout = make_small_layout();
    input.layout.tile_quads = 128;
    input.layout.tiles_x = 3;
    input.layout.tiles_z = 3;
    const auto data = bake_terrain(input);
    require(data && data->is_complete(), "the bake is complete");
    terrain_renderer renderer;
    for(const uint32_t patch : {16u, 32u, 64u})
    {
        for(const float detail : {8.0f, 40.0f, 120.0f})
        {
            terrain_draw draw;
            draw.data = data;
            draw.settings.patch_quads = patch;
            draw.settings.detail_distance = detail;
            for(const math::vec3 camera : {math::vec3(5.0f, 2.0f, 5.0f), math::vec3(190.0f, 30.0f, 200.0f), math::vec3(-80.0f, 10.0f, 500.0f)})
            {
                renderer.select(draw, camera, nullptr);
                check_selection(draw,
                                "patch " + std::to_string(patch) + ", detail " + std::to_string(int(detail)) + ", camera at " +
                                    std::to_string(int(camera.x)) + "," + std::to_string(int(camera.z)));
            }
        }
    }
}

void test_modifiers_go_to_the_terrain_under_them()
{
    scene scn("terrain_test");
    auto terrain_entity = scn.create_entity("Terrain");
    auto& terrain = terrain_entity.emplace<terrain_component>();
    terrain.set_layout(make_small_layout());
    terrain_entity.get<transform_component>().set_position_global(math::vec3(100.0f, 0.0f, 0.0f));

    // Two heightmaps over it, the later Order first in the scene, and one outside it.
    auto second = scn.create_entity("second");
    second.get<transform_component>().set_position_global(math::vec3(150.0f, 0.0f, 50.0f));
    auto& second_map = second.emplace<terrain_heightmap_component>();
    second_map.modifier.order = 5.0f;
    second_map.height_offset = 3.0f;
    auto first = scn.create_entity("first");
    first.get<transform_component>().set_position_global(math::vec3(120.0f, 0.0f, 20.0f));
    auto& first_map = first.emplace<terrain_heightmap_component>();
    first_map.modifier.order = 1.0f;
    auto outside = scn.create_entity("outside");
    outside.get<transform_component>().set_position_global(math::vec3(-50.0f, 0.0f, 0.0f));
    outside.emplace<terrain_heightmap_component>();

    auto& registry = *scn.registry;
    check(find_terrain_under(registry, math::vec3(120.0f, 0.0f, 20.0f)) == terrain_entity.entity(), "a modifier over the terrain shapes it");
    check(find_terrain_under(registry, math::vec3(-50.0f, 0.0f, 0.0f)) == entt::null, "one beside it shapes none");

    // A larger terrain around this one: a modifier under it in the hierarchy shapes it, though the smaller one is under
    // the modifier too.
    auto range = scn.create_entity("range");
    range.get<transform_component>().set_position_global(math::vec3(-1000.0f, 0.0f, -1000.0f));
    auto& range_terrain = range.emplace<terrain_component>();
    terrain_layout range_layout = range_terrain.get_layout();
    range_layout.sample_spacing = 16.0f;
    range_layout.tile_quads = 64;
    range_layout.tiles_x = 2;
    range_layout.tiles_z = 2;
    range_terrain.set_layout(range_layout);
    auto range_map = scn.create_entity("range heights", range);
    range_map.get<transform_component>().set_position_global(math::vec3(120.0f, 0.0f, 20.0f));
    range_map.emplace<terrain_heightmap_component>();
    check(find_modifier_terrain(registry, range_map.entity()) == range.entity(),
          "a modifier under a terrain in the hierarchy shapes that one, where terrains overlap");
    check(find_modifier_terrain(registry, first.entity()) == terrain_entity.entity(),
          "one under no terrain shapes the smallest terrain under it");

    const auto request = make_terrain_bake_request(registry, terrain_entity.entity());
    check_eq(request.input.modifiers.size(), 2u, "the two modifiers over it, not the one outside nor the range's");
    if(request.input.modifiers.size() == 2)
    {
        // The first applies first: its area is around (20, 20) of the terrain's local space.
        const terrain_area area = request.input.modifiers[0]->get_area();
        check_near((area.min.x + area.max.x) * 0.5f, 20.0f, 0.001f, "the lower Order applies first, in the terrain's local space");
    }

    second_map.height_offset = 4.0f;
    const auto changed = make_terrain_bake_request(registry, terrain_entity.entity());
    check(changed.signature != request.signature, "a changed setting changes the request");
    second_map.modifier.enabled = false;
    const auto disabled = make_terrain_bake_request(registry, terrain_entity.entity());
    check_eq(disabled.input.modifiers.size(), 1u, "a disabled modifier is left out");
    scn.unload();
}

/// Drops spheres on a baked terrain on @p type's backend, the way physics_system steps it: one over a plateau comes to
/// rest on the surface the queries give; one over a hole falls through it where the backend cuts holes.
void test_colliders_hold_a_sphere(rtti::context& ctx, physics_backend_type type, const char* name)
{
    std::printf("test_colliders_hold_a_sphere (%s)\n", name);
    auto input = make_hills_input();
    // A flat plateau among the hills, so the sphere comes to rest instead of rolling away.
    terrain_area plateau;
    plateau.min = math::vec2(60.0f, 30.0f);
    plateau.max = math::vec2(80.0f, 50.0f);
    auto flat = make_image(2,
                           2,
                           [](uint32_t /*x*/, uint32_t /*y*/)
                           {
                               return 0.0f;
                           });
    input.modifiers.push_back(std::make_shared<terrain_heightmap_op>(flat, plateau, make_heights(20.0f, 1.0f)));
    terrain_area hole;
    hole.min = math::vec2(150.0f, 70.0f);
    hole.max = math::vec2(160.0f, 80.0f);
    input.modifiers.push_back(std::make_shared<test_hole_op>(hole));
    input.cook_box3d = type == physics_backend_type::box3d;
    const auto data = bake_terrain(input);
    check(data != nullptr, "the terrain bakes");
    if(!data)
    {
        return;
    }

    auto& registry = *ctx.get_cached<ecs>().get_scene().registry;
    auto backend = create_physics_backend(type);
    backend->init();
    const math::vec3 origin(-20.0f, 3.0f, 10.0f);
    auto terrain_entity = scene::create_entity(registry, "terrain");
    terrain_entity.get<transform_component>().set_position_global(origin);
    auto spawn_sphere = [&](const char* sphere_name, const math::vec2& local)
    {
        auto e = scene::create_entity(registry, sphere_name);
        e.get<transform_component>().set_position_global(origin + math::vec3(local.x, 60.0f, local.y));
        (void)e.get_or_emplace<active_component>();
        auto& body = e.emplace<physics_component>();
        body.set_body_type(rigidbody_type::dynamic);
        body.set_is_using_gravity(true);
        physics_compound_shape compound;
        physics_sphere_shape sphere;
        sphere.radius = 0.5f;
        compound.shape = sphere;
        body.set_shapes({compound});
        return e;
    };
    auto resting = spawn_sphere("resting", math::vec2(70.0f, 40.0f));
    auto falling = spawn_sphere("falling", math::vec2(155.0f, 75.0f));

    backend->on_play_begin(ctx);
    physical_terrain terrain;
    terrain.data = data;
    terrain.origin = origin;
    backend->set_terrain_colliders(terrain_entity, terrain);
    const delta_t dt(1.0f / 60.0f);
    for(int i = 0; i < 600; ++i)
    {
        backend->sync_to_physics(ctx, dt);
        backend->simulate(dt);
        backend->sync_from_physics(ctx);
        backend->dispatch_contacts(ctx);
    }
    const math::vec3 rest = resting.get<transform_component>().get_position_global();
    const auto ground = data->sample_height(math::vec2(rest.x - origin.x, rest.z - origin.z));
    check(ground.has_value(), std::string(name) + ": the resting sphere is over the terrain");
    if(ground)
    {
        check_near(rest.y - origin.y, *ground + 0.5f, 0.05f, std::string(name) + ": a sphere rests on the surface the queries give");
    }
    const math::vec3 fell = falling.get<transform_component>().get_position_global();
    if(type == physics_backend_type::box3d)
    {
        check(fell.y < origin.y - 20.0f, std::string(name) + ": a sphere over a hole falls through it");
    }
    else
    {
        check(fell.y > origin.y, std::string(name) + ": a backend without holes holds a sphere over one");
    }

    backend->remove_terrain_colliders(terrain_entity);
    backend->on_play_end(ctx);
    scene::destroy_entity(resting);
    scene::destroy_entity(falling);
    scene::destroy_entity(terrain_entity);
    backend->deinit();
}

void run_terrain_suite(rtti::context& ctx)
{
    RUN_CASE(test_layout_snaps_and_stores_heights());
    RUN_CASE(test_bake_is_deterministic());
    RUN_CASE(test_tiles_agree_at_their_seams(make_hills_input(), "hills"));
    RUN_CASE(test_tiles_agree_at_their_seams(make_shaped_input(), "noise, flatten and stamps"));
    RUN_CASE(test_height_blends());
    RUN_CASE(test_layer_tiling());
    RUN_CASE(test_flatten_modes());
    RUN_CASE(test_noise());
    RUN_CASE(test_hole_modifier());
    RUN_CASE(test_rebake_matches_a_full_bake());
    RUN_CASE(test_gi_representation());
    RUN_CASE(test_node_bounds_hold_their_samples());
    RUN_CASE(test_heightmap_sets_heights());
    RUN_CASE(test_queries_follow_the_triangles());
    RUN_CASE(test_holes_let_queries_through());
    RUN_CASE(test_box3d_cook_matches());
    RUN_CASE(test_bake_survives_its_file());
    RUN_CASE(test_paint_makes_the_control_map());
    RUN_CASE(test_selection_covers_the_terrain_once());
    RUN_CASE(test_patches_meet_on_cliffs());
    RUN_CASE(test_modifiers_go_to_the_terrain_under_them());
    RUN_CASE(test_colliders_hold_a_sphere(ctx, physics_backend_type::box3d, "Box3D"));
    RUN_CASE(test_colliders_hold_a_sphere(ctx, physics_backend_type::bullet, "Bullet"));
}

} // namespace

REGISTER_TEST_SUITE("terrain", run_terrain_suite)
