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
 *   - a sphere dropped on the colliders rests on the surface the queries give, and falls through a hole;
 *   - a selection of one level covers the terrain once, at that level, without morphing;
 *   - the terrain sun shadow map's frame maps world points to its texels and steps toward the sun; its key follows
 *     the sun's rounded direction, the casters and the resolution, and nothing else; a scene without a terrain that
 *     casts shadows keeps no texture; and its sweep, run as fs_terrain_sun_shadow.eshader runs it with RG16F's
 *     rounding, gives a ridge its analytic shadow and matches a march along each texel's sun ray.
 */

#include "../tests.h"
#include "contact_recorder.h"

#include <engine/assets/asset_manager.h>
#include <engine/ecs/components/transform_component.h>
#include <engine/ecs/ecs.h>
#include <engine/ecs/scene.h>
#include <engine/foliage/foliage_far_canopy.h>
#include <engine/physics/backend/physics_backend.h>
#include <engine/physics/ecs/components/physics_component.h>
#include <engine/physics/surface_material.h>
#include <engine/rendering/camera.h>
#include <engine/settings/settings.h>
#include <engine/terrain/ecs/components/terrain_component.h>
#include <engine/terrain/terrain_bake.h>
#include <engine/terrain/terrain_gi.h>
#include <engine/terrain/terrain_modifiers.h>
#include <engine/terrain/terrain_renderer.h>
#include <engine/terrain/terrain_sun_shadow.h>
#include <engine/meta/ecs/components/terrain_component.hpp>
#include <engine/threading/threader.h>
#include <serialization/associative_archive.h>

#include <box3d/box3d.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <limits>
#include <regex>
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

/// Error allowances a perspective view gives a selection, in metres per metre of distance: about a tenth of a pixel, two
/// pixels and fifteen pixels of a view 1080 pixels high with a 60 degree field of view.
constexpr std::array<terrain_error_allowance, 3> TEST_ERROR_ALLOWANCES = {{{0.0001f, 0.0f}, {0.002f, 0.0f}, {0.016f, 0.0f}}};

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

/// A flat terrain at @p height over @p layout, with @p modifiers after it.
auto bake_flat_with(float height,
                    std::vector<std::shared_ptr<terrain_modifier_op>> modifiers,
                    const terrain_layout& layout = make_small_layout()) -> std::shared_ptr<terrain_data>
{
    terrain_bake_input input;
    input.layout = layout;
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
        same = same && first->tiles[i].atlas == second->tiles[i].atlas && first->tiles[i].node_bounds == second->tiles[i].node_bounds &&
               first->tiles[i].node_errors == second->tiles[i].node_errors;
    }
    check(same, "parallel and serial bakes make the same bytes");

    auto changed = make_hills_input();
    changed.layout.height_max = 60.0f;
    check(compute_terrain_bake_key(changed) != first->key, "another height range is another key");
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

/// The height of sample (@p x, @p z) of @p tile's atlas level @p level, counted from the level's first sample.
auto read_level_height(const terrain_layout& layout, const terrain_tile& tile, uint32_t level, int32_t x, int32_t z) -> float
{
    const math::uvec2 origin = layout.get_atlas_level_origin(level);
    return layout.decode_height(tile.atlas[size_t(int32_t(origin.y) + 1 + z) * layout.get_atlas_width() + size_t(int32_t(origin.x) + 1 + x)]);
}

/// The surface atlas level @p level draws over @p tile at point (@p x, @p z), in level-0 quads from the tile's corner:
/// its quads split along the diagonal from (1, 0) to (0, 1), as the patch mesh splits them.
auto read_drawn_surface(const terrain_layout& layout, const terrain_tile& tile, uint32_t level, float x, float z) -> float
{
    const float scale = float(1u << level);
    const int32_t last = int32_t(layout.get_atlas_level_samples(level)) - 2;
    const int32_t cx = std::min(int32_t(x / scale), last);
    const int32_t cz = std::min(int32_t(z / scale), last);
    const float fx = x / scale - float(cx);
    const float fz = z / scale - float(cz);
    const float h00 = read_level_height(layout, tile, level, cx, cz);
    const float h10 = read_level_height(layout, tile, level, cx + 1, cz);
    const float h01 = read_level_height(layout, tile, level, cx, cz + 1);
    const float h11 = read_level_height(layout, tile, level, cx + 1, cz + 1);
    return fx + fz <= 1.0f ? h00 + (h10 - h00) * fx + (h01 - h00) * fz
                           : h11 + (h01 - h11) * (1.0f - fx) + (h10 - h11) * (1.0f - fz);
}

/// Checks @p data's node errors against the drawn surfaces, at points between samples too: each node's error at each
/// level holds the most its level surface lies from its level-0 surface, rounded up by less than a height step.
/// The largest error, in metres.
auto check_node_errors(const terrain_data& data, const std::string& what) -> float
{
    const terrain_layout& layout = data.layout;
    const float step = layout.get_height_step();
    float largest = 0.0f;
    size_t under = 0;
    size_t loose = 0;
    // Samples and points a third and two thirds between them: the surfaces differ most at samples.
    constexpr uint32_t SUBDIVISIONS = 3;
    for(const auto& tile : data.tiles)
    {
        for(uint32_t level = 1; level < layout.get_atlas_level_count(); ++level)
        {
            for(uint32_t node_level = 0; node_level < layout.get_node_level_count(); ++node_level)
            {
                const uint32_t quads = terrain_layout::MIN_PATCH_QUADS << node_level;
                const uint32_t per_edge = layout.get_nodes_per_edge(node_level);
                for(uint32_t nz = 0; nz < per_edge; ++nz)
                {
                    for(uint32_t nx = 0; nx < per_edge; ++nx)
                    {
                        const uint32_t node = layout.get_node_level_offset(node_level) + nz * per_edge + nx;
                        float measured = 0.0f;
                        for(uint32_t sz = nz * quads * SUBDIVISIONS; sz <= (nz + 1) * quads * SUBDIVISIONS; ++sz)
                        {
                            for(uint32_t sx = nx * quads * SUBDIVISIONS; sx <= (nx + 1) * quads * SUBDIVISIONS; ++sx)
                            {
                                const float x = float(sx) / float(SUBDIVISIONS);
                                const float z = float(sz) / float(SUBDIVISIONS);
                                measured = std::max(measured, std::abs(read_drawn_surface(layout, tile, level, x, z) -
                                                                       read_drawn_surface(layout, tile, 0, x, z)));
                            }
                        }
                        const float stored = tile.get_node_error(layout, node, level);
                        under += stored + 1.0e-3f < measured ? 1 : 0;
                        loose += stored > measured + step + 1.0e-3f ? 1 : 0;
                        largest = std::max(largest, stored);
                    }
                }
            }
        }
    }
    check_eq(under, 0u, what + ": no node's surface lies farther from level 0 than its error says");
    check_eq(loose, 0u, what + ": each error is the most its surface lies off, rounded up by less than a height step");
    return largest;
}

void test_node_errors_bound_the_drawn_surface()
{
    const auto hills = bake_terrain(make_hills_input());
    require(hills && hills->is_complete(), "the hills bake");
    check(check_node_errors(*hills, "hills") > 0.0f, "hills draw off level 0 at coarser levels");

    terrain_bake_input flat;
    flat.layout = make_small_layout();
    terrain_area all;
    all.min = math::vec2(0.0f);
    all.max = flat.layout.get_size();
    flat.modifiers.push_back(std::make_shared<terrain_flatten_op>(all, 5.0f, terrain_height_blend::replace, 0.0f));
    const auto plane = bake_terrain(flat);
    require(plane && plane->is_complete(), "the plane bakes");
    check_eq(check_node_errors(*plane, "plane"), 0.0f, "a plane draws the same at every level");

    // A 20 m spike on the plane: only the nodes that hold it, or touch the samples its filtered levels spread to, err.
    terrain_bake_input spiked = flat;
    terrain_area spike;
    spike.min = math::vec2(100.0f, 30.0f);
    spike.max = math::vec2(101.0f, 31.0f);
    spiked.modifiers.push_back(std::make_shared<terrain_flatten_op>(spike, 25.0f, terrain_height_blend::replace, 0.0f));
    const auto pin = bake_terrain(spiked);
    require(pin && pin->is_complete(), "the spike bakes");
    check(check_node_errors(*pin, "spike") > 10.0f, "a spike draws far off level 0 at coarser levels");
    const terrain_layout& layout = pin->layout;
    size_t far_errors = 0;
    for(uint32_t tile = 0; tile < layout.get_tile_count(); ++tile)
    {
        const uint32_t tile_x = tile % layout.tiles_x;
        const uint32_t tile_z = tile / layout.tiles_x;
        const uint32_t per_edge = layout.get_nodes_per_edge(0);
        for(uint32_t nz = 0; nz < per_edge; ++nz)
        {
            for(uint32_t nx = 0; nx < per_edge; ++nx)
            {
                const float x0 = float(tile_x * layout.tile_quads + nx * terrain_layout::MIN_PATCH_QUADS);
                const float z0 = float(tile_z * layout.tile_quads + nz * terrain_layout::MIN_PATCH_QUADS);
                const bool is_near = x0 <= 140.0f && x0 + 16.0f >= 60.0f && z0 <= 70.0f && z0 + 16.0f >= -10.0f;
                for(uint32_t level = 1; level < layout.get_atlas_level_count(); ++level)
                {
                    far_errors += !is_near && pin->tiles[tile].get_node_error(layout, nz * per_edge + nx, level) > 0.0f ? 1 : 0;
                }
            }
        }
    }
    check_eq(far_errors, 0u, "nodes far from the spike draw the plane exactly at every level");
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

    const terrain_contents all;
    check(match_terrain_contents(data, all) == data, "data that matches is shared, not copied");
    check(tile.gi != nullptr, "a bake carries the tile's GI representation");
    terrain_contents no_gi;
    no_gi.gi = false;
    const auto without_gi = match_terrain_contents(data, no_gi);
    check(without_gi != data && without_gi->get_tile(0, 0).gi == nullptr &&
              without_gi->get_tile(0, 0).box3d_height_field == tile.box3d_height_field,
          "a deploy for a profile without GI ships no GI data and keeps the collision");
    check(match_terrain_contents(without_gi, no_gi) == without_gi, "data without GI is shared too");
    check(match_terrain_contents(without_gi, all) == without_gi, "GI left out stays out: it is never baked back");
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
        same = a.atlas == b.atlas && a.node_bounds == b.node_bounds && a.node_errors == b.node_errors && a.holes == b.holes &&
               a.box3d_height_field == b.box3d_height_field && a.control == b.control;
    }
    check(same, "and every tile's bytes");
    check(load_terrain_data(fs::resolve_protocol("app:/terrain_test/missing.tdata")) == nullptr, "a missing file reads as none");

    terrain_data bare;
    bare.layout = data->layout;
    bare.key = data->key;
    bare.tiles = data->tiles;
    bare.tiles.back().box3d_height_field.clear();
    require(save_terrain_data(path, bare), "a bake without a tile's collision is written");
    check(load_terrain_data(path) == nullptr, "and reads as none, so the terrain is baked again");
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
        same = same && a.atlas == b.atlas && a.node_bounds == b.node_bounds && a.node_errors == b.node_errors &&
               a.holes == b.holes && a.control == b.control && a.box3d_height_field == b.box3d_height_field;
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
        for(const auto& point : {first, second})
        {
            const math::vec2 world(draw.origin.x + point.x * layout.sample_spacing, draw.origin.z + point.y * layout.sample_spacing);
            const float distance = terrain_renderer::get_lod_distance(draw, world);
            // The finer has reached its reach there; the coarser has not begun to morph.
            const float fine = terrain_renderer::get_morph_reach(draw, uint32_t(std::min(a, b)), world);
            const float coarse = terrain_renderer::get_morph_reach(draw, uint32_t(std::max(a, b)), world);
            cracks += distance < fine || distance > (1.0f - TERRAIN_MORPH_SHARE) * coarse ? 1 : 0;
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
            for(const auto& allowance : TEST_ERROR_ALLOWANCES)
            {
                for(const math::vec3 camera : {math::vec3(195.0f, 2.0f, 80.0f),
                                               math::vec3(170.0f, 302.0f, 80.0f),
                                               math::vec3(120.0f, 30.0f, 140.0f),
                                               math::vec3(120.0f, 290.0f, 80.0f),
                                               math::vec3(-60.0f, 500.0f, 300.0f)})
                {
                    renderer.select(draw, camera, nullptr, allowance);
                    const std::string where = "patch " + std::to_string(patch) + ", detail " + std::to_string(int(detail)) +
                                              ", allowance " + std::to_string(allowance.per_distance) + ", camera at " +
                                              std::to_string(int(camera.x)) + "," + std::to_string(int(camera.y)) + "," +
                                              std::to_string(int(camera.z));
                    check_selection(draw, where);
                    edges += check_patch_edges(draw, where);
                }
            }
        }
    }
    check(edges > 0, "the cameras see levels meet");

    // A camera 290 m above the flat ground, 30 m from the pad's 300 m top: the top is as near as it is, not as far as
    // the ground under the camera is below.
    terrain_draw draw;
    draw.data = data;
    renderer.select(draw, math::vec3(120.0f, 290.0f, 80.0f), nullptr, TEST_ERROR_ALLOWANCES[1]);
    const float to_top = terrain_renderer::get_lod_distance(draw, math::vec2(150.0f, 80.0f));
    check(to_top <= 30.5f, "a pad rising to a high camera is measured at its own distance, " + std::to_string(to_top) + " m");
    // Far from anything taller, a high camera's distances still count its height.
    renderer.select(draw, math::vec3(20.0f, 50.0f, 20.0f), nullptr, TEST_ERROR_ALLOWANCES[1]);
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
                renderer.select(draw, camera, nullptr, TEST_ERROR_ALLOWANCES[1]);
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

/// Steps the physics the way physics_system does.
void step_physics(rtti::context& ctx, physics_backend& backend, int count)
{
    const delta_t dt(1.0f / 60.0f);
    for(int i = 0; i < count; ++i)
    {
        backend.sync_to_physics(ctx, dt);
        backend.simulate(dt);
        backend.sync_from_physics(ctx);
        backend.dispatch_contacts(ctx);
    }
}

/// Drops spheres on a baked terrain, the way physics_system steps it: one over a plateau comes to rest on the surface
/// the queries give; one over a hole falls through it.
void test_colliders_hold_a_sphere(rtti::context& ctx)
{
    std::printf("test_colliders_hold_a_sphere\n");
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
    const auto data = bake_terrain(input);
    check(data != nullptr, "the terrain bakes");
    if(!data)
    {
        return;
    }

    auto& registry = *ctx.get_cached<ecs>().get_scene().registry;
    auto backend = create_physics_backend();
    backend->init();
    const math::vec3 origin(-20.0f, 3.0f, 10.0f);
    auto terrain_entity = scene::create_entity(registry, "terrain");
    terrain_entity.get<transform_component>().set_position_global(origin);
    (void)terrain_entity.get_or_emplace<active_component>();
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
    auto zone = spawn_sphere("zone", math::vec2(70.0f, 40.0f));
    zone.get<transform_component>().set_position_global(origin + math::vec3(70.0f, 23.0f, 40.0f));
    zone.get<transform_component>().set_scale_global(math::vec3(8.0f));
    zone.get<physics_component>().set_body_type(rigidbody_type::static_body);
    zone.get<physics_component>().set_is_sensor(true);
    contact_recorder heard;
    heard.hear(terrain_entity);
    heard.hear(zone);
    backend->set_contact_listener(heard);

    backend->on_play_begin(ctx);
    physical_terrain terrain;
    terrain.data = data;
    terrain.origin = origin;
    backend->set_terrain_colliders(terrain_entity, terrain);
    const auto step = [&](int count)
    {
        step_physics(ctx, *backend, count);
    };
    step(600);
    const math::vec3 rest = resting.get<transform_component>().get_position_global();
    const auto ground = data->sample_height(math::vec2(rest.x - origin.x, rest.z - origin.z));
    check(ground.has_value(), "the resting sphere is over the terrain");
    if(ground)
    {
        check_near(rest.y - origin.y, *ground + 0.5f, 0.05f, "a sphere rests on the surface the queries give");
    }
    const math::vec3 fell = falling.get<transform_component>().get_position_global();
    check(fell.y < origin.y - 20.0f, "a sphere over a hole falls through it");

    const auto landings = heard.find(terrain_entity, resting, false);
    check(!landings.empty(), "a terrain hears of what lands on it");
    // About 37 m of fall to the plateau.
    check(!landings.empty() && contact_recorder::get_speed(landings.front()) > 20.0f,
          "and how hard it landed");
    const int ended = heard.count_ended(terrain_entity, resting);
    check_eq(int(landings.size()) - ended, 1, "the sphere at rest still touches it");
    check(heard.count_begun(zone, resting) >= 1, "a sensor on the terrain hears of the sphere");
    check_eq(heard.count_begun(zone, terrain_entity), 0, "but not of the terrain it stands in");

    // Turned off, its colliders stand until its system takes them away.
    terrain_entity.remove<active_component>();
    step(2);
    check_eq(heard.count_begun(terrain_entity, resting), int(landings.size()),
             "nothing meets a terrain that is turned off");
    (void)terrain_entity.get_or_emplace<active_component>();
    step(1);
    check_eq(heard.count_begun(terrain_entity, resting), int(landings.size()) + 1,
             "and what rests on it meets it once it is on again");

    // Made again as they were, as an edit of the terrain does.
    backend->set_terrain_colliders(terrain_entity, terrain);
    step(1);
    check_eq(heard.count_ended(terrain_entity, resting), ended,
             "terrain colliders made again keep what rests on them");

    backend->remove_terrain_colliders(terrain_entity);
    step(1);
    const auto partings = heard.find(terrain_entity, resting, true);
    check(int(partings.size()) == ended + 1 && partings.back().reason == contact_end_reason::separated,
          "taking them away ends the contact");
    step(60);
    check(resting.get<transform_component>().get_position_global().y < rest.y - 1.0f,
          "and what slept on them falls");
    backend->on_play_end(ctx);
    check(!terrain_entity.all_of<contact_participant>(), "play leaves nothing on the terrain");
    scene::destroy_entity(zone);
    scene::destroy_entity(resting);
    scene::destroy_entity(falling);
    scene::destroy_entity(terrain_entity);
    backend->deinit();
}

/// A body that spans hundreds of the ground's triangles lies on all of them.
void test_a_long_body_lies_on_fine_ground(rtti::context& ctx)
{
    std::printf("test_a_long_body_lies_on_fine_ground\n");
    terrain_layout layout = make_small_layout();
    layout.sample_spacing = 0.2f;
    const auto data = bake_flat_with(5.0f, {}, layout);
    require(data != nullptr, "the terrain bakes");

    auto& registry = *ctx.get_cached<ecs>().get_scene().registry;
    auto backend = create_physics_backend();
    backend->init();
    auto ground = scene::create_entity(registry, "ground");
    (void)ground.get_or_emplace<active_component>();
    auto log = scene::create_entity(registry, "log");
    const math::quat along_a_diagonal = math::angleAxis(math::radians(45.0f), math::vec3(0.0f, 1.0f, 0.0f)) *
                                        math::angleAxis(math::radians(90.0f), math::vec3(0.0f, 0.0f, 1.0f));
    log.get<transform_component>().set_position_global(math::vec3(6.0f, 7.0f, 6.0f));
    log.get<transform_component>().set_rotation_global(along_a_diagonal);
    (void)log.get_or_emplace<active_component>();
    auto& body = log.emplace<physics_component>();
    body.set_body_type(rigidbody_type::dynamic);
    body.set_is_using_gravity(true);
    physics_compound_shape compound;
    physics_capsule_shape capsule;
    capsule.radius = 0.5f;
    capsule.length = 5.0f;
    compound.shape = capsule;
    body.set_shapes({compound});

    backend->on_play_begin(ctx);
    physical_terrain terrain;
    terrain.data = data;
    backend->set_terrain_colliders(ground, terrain);
    step_physics(ctx, *backend, 180);
    check_near(log.get<transform_component>().get_position_global().y, 5.5f, 0.05f,
               "a log of 5 m lies on ground of 0.2 m quads");
    backend->on_play_end(ctx);
    scene::destroy_entity(log);
    scene::destroy_entity(ground);
    backend->deinit();
}

/// The ground is of the material of the layer painted most there, and of the terrain's own where that layer has none.
void test_surface_material_follows_the_paint(rtti::context& ctx)
{
    std::printf("test_surface_material_follows_the_paint\n");
    auto& am = ctx.get_cached<asset_manager>();
    const auto make_material = [&](const std::string& name, float friction)
    {
        auto material = std::make_shared<physics_material>();
        material->friction = friction;
        return am.get_asset_from_instance<physics_material>("runtime:/tests/" + name + ".phyrmat", material);
    };
    const auto soil = make_material("surface_soil", 0.9f);
    const auto rock = make_material("surface_rock", 0.1f);
    terrain_area painted;
    painted.min = math::vec2(70.0f, 10.0f);
    painted.max = math::vec2(120.0f, 60.0f);
    terrain_paint_settings paint;
    paint.layer = 1;
    const auto data = bake_flat_with(5.0f, {std::make_shared<terrain_paint_op>(nullptr, painted, paint)});
    require(data && data->is_complete(), "the painted bake is complete");

    auto& registry = *ctx.get_cached<ecs>().get_scene().registry;
    auto ground = scene::create_entity(registry, "ground");
    auto& terrain = ground.emplace<terrain_component>();
    terrain.set_layout(data->layout);
    terrain.set_physics_material(soil);
    std::vector<terrain_layer> layers(2);
    layers[1].physics = rock;
    terrain.set_layers(layers);
    terrain.set_data(data);
    const math::vec3 origin = terrain.get_origin();
    check(get_surface_material(ground, origin + math::vec3(95.0f, 5.0f, 35.0f)) == rock, "the painted layer's own");
    check(get_surface_material(ground, origin + math::vec3(20.0f, 5.0f, 20.0f)) == soil,
          "the terrain's own where the layer painted has none");
    check(get_surface_material(ground, origin + math::vec3(-50.0f, 5.0f, 20.0f)) == soil, "and past its edge");

    // What bodies slide on is what the query names.
    const auto surfaces = terrain.get_layer_surfaces();
    check(surfaces.size() == 2 && surfaces[0].friction == soil.get()->friction &&
              surfaces[1].friction == rock.get()->friction,
          "the colliders' surface of a layer without a material is the terrain's");
    layers[1].physics = {};
    terrain.set_layers(layers);
    check(terrain.get_layer_surfaces().empty(), "no layer with a material of its own leaves the terrain's everywhere");
    scene::destroy_entity(ground);
    am.unload_asset<physics_material>(soil.id());
    am.unload_asset<physics_material>(rock.id());
}

void test_select_level_covers_the_terrain_once()
{
    terrain_bake_input input;
    input.layout = make_small_layout();
    input.layout.tile_quads = 128;
    input.layout.tiles_x = 3;
    input.layout.tiles_z = 2;
    const auto data = bake_terrain(input);
    require(data && data->is_complete(), "the bake is complete");
    terrain_renderer renderer;
    for(const uint32_t patch : {16u, 32u, 64u})
    {
        terrain_draw draw;
        draw.data = data;
        draw.settings.patch_quads = patch;
        // The coarsest level a patch of this size has: 128 quads a tile.
        const uint32_t top = patch == 16u ? 3u : (patch == 32u ? 2u : 1u);
        for(const uint32_t level : {0u, 1u, 2u, 7u})
        {
            renderer.select_level(draw, level);
            const std::string where = "one level, patch " + std::to_string(patch) + ", level " + std::to_string(level);
            check_selection(draw, where);
            const uint32_t wanted = std::min(level, top);
            const bool is_one_level = std::all_of(draw.patches.begin(),
                                                  draw.patches.end(),
                                                  [&](const terrain_patch& selected)
                                                  {
                                                      return selected.level == wanted && selected.grid_quads == patch;
                                                  });
            check(is_one_level, where + ": every patch at the level asked for, or the coarsest");
            const bool never_morphs = std::all_of(draw.patches.begin(),
                                                  draw.patches.end(),
                                                  [](const terrain_patch& selected)
                                                  {
                                                      return selected.reach == math::vec4(TERRAIN_NEVER_MORPHS);
                                                  });
            check(!draw.morphs && never_morphs && terrain_renderer::get_morph_reach(draw, wanted, math::vec2(10.0f)) == TERRAIN_NEVER_MORPHS,
                  where + ": the patches do not morph");
        }
        renderer.select(draw, math::vec3(5.0f, 2.0f, 5.0f), nullptr, TEST_ERROR_ALLOWANCES[1]);
        check(draw.morphs, "a camera's selection morphs again");
    }
}

/// How a device rounds a value it writes to an RG16F target: to the nearest half float (ties to even), or toward zero,
/// which D3D and Vulkan also allow.
enum class half_rounding
{
    nearest,
    toward_zero,
};

/// @p value as an RG16F target stores it under @p rounding.
auto round_to_half(float value, half_rounding rounding) -> float
{
    if(value == 0.0f || !std::isfinite(value))
    {
        return value;
    }
    const int exponent = std::max(std::ilogb(value), -14);
    const float ulp = std::ldexp(1.0f, exponent - 10);
    const float steps = value / ulp;
    return (rounding == half_rounding::nearest ? std::nearbyint(steps) : std::trunc(steps)) * ulp;
}

/// The step a half float takes at @p value's size.
auto get_half_step(float value) -> float
{
    return std::ldexp(1.0f, std::max(std::ilogb(std::max(std::abs(value), 1.0e-4f)), -14) - 10);
}

/// The texel of a sun shadow map: S and L.
struct shadow_texel
{
    float height = TERRAIN_SUN_SHADOW_NONE;
    float distance = 0.0f;
};

/// The height above the base of grid texel @p along the major axis and @p across it, TERRAIN_SUN_SHADOW_NONE off the
/// grid: @p grid's x runs along world x, its rows from the box's +z edge.
auto read_grid(const terrain_sun_shadow_frame& frame, const std::vector<float>& grid, int along, int across) -> float
{
    const int x = frame.is_major_x ? along : across;
    const int y = frame.is_major_x ? across : along;
    const bool is_inside = x >= 0 && y >= 0 && x < int(frame.grid_size.x) && y < int(frame.grid_size.y);
    return is_inside ? grid[size_t(y) * frame.grid_size.x + x] : TERRAIN_SUN_SHADOW_NONE;
}

/// What the sweep's first pass reads @p steps ahead of map texel (@p x, @p y): the grid along the texel's sun ray,
/// between the two grid texels across it, mixed where both are known, else the nearer's.
auto read_grid_ahead(const terrain_sun_shadow_frame& frame, const std::vector<float>& grid, int x, int y, float steps) -> float
{
    const int ahead = x + int(frame.direction * steps);
    const float along = float(ahead) + 0.5f;
    const float across = float(y) + 0.5f - frame.row_offset + frame.shear * along - 0.5f;
    const float first = std::floor(across);
    const float weight = across - first;
    const float a = read_grid(frame, grid, ahead, int(first));
    const float b = read_grid(frame, grid, ahead, int(first) + 1);
    if(a > TERRAIN_SUN_SHADOW_KNOWN && b > TERRAIN_SUN_SHADOW_KNOWN)
    {
        return a * (1.0f - weight) + b * weight;
    }
    return weight < 0.5f ? a : b;
}

/// The texels of @p frame's map the tests compare: the rows its sun fills.
auto get_swept_count(const terrain_sun_shadow_frame& frame) -> size_t
{
    return size_t(frame.swept.x) * frame.swept.y;
}

/// The map of @p frame over the height grid @p grid (heights above the base, TERRAIN_SUN_SHADOW_NONE where no terrain
/// is), over the rows its sun fills, as the GPU builds it: the passes of fs_terrain_sun_shadow.eshader, each pass's
/// result rounded as an RG16F target stores it under @p rounding.
auto sweep_sun_shadow(const terrain_sun_shadow_frame& frame, const std::vector<float>& grid, half_rounding rounding = half_rounding::nearest)
    -> std::vector<shadow_texel>
{
    const int width = int(frame.swept.x);
    const int height = int(frame.swept.y);
    std::vector<shadow_texel> source(get_swept_count(frame));
    std::vector<shadow_texel> result(source.size());
    for(uint32_t index = 0; index < frame.pass_count; ++index)
    {
        const terrain_sun_shadow_pass pass = get_terrain_sun_shadow_pass(frame, index);
        for(int y = 0; y < height; ++y)
        {
            for(int x = 0; x < width; ++x)
            {
                shadow_texel kept;
                if(index == 0)
                {
                    kept = {read_grid_ahead(frame, grid, x, y, pass.steps) - pass.drop, pass.distance};
                }
                else
                {
                    // From the nearest ground to the farthest: the nearer wins a tie.
                    kept = source[size_t(y) * width + x];
                    for(uint32_t strides = 1; strides < TERRAIN_SUN_SHADOW_RADIX; ++strides)
                    {
                        const int ahead = x + int(frame.direction * pass.steps) * int(strides);
                        if(ahead < 0 || ahead >= width)
                        {
                            continue;
                        }
                        shadow_texel reached = source[size_t(y) * width + ahead];
                        reached.height -= pass.drop * float(strides);
                        reached.distance += pass.distance * float(strides);
                        kept = reached.height > kept.height ? reached : kept;
                    }
                }
                result[size_t(y) * width + x] = {round_to_half(std::max(kept.height, TERRAIN_SUN_SHADOW_NONE), rounding),
                                                 round_to_half(std::min(kept.distance, TERRAIN_SUN_SHADOW_MAX_DISTANCE), rounding)};
            }
        }
        std::swap(source, result);
    }
    return source;
}

/// The map of @p frame over @p grid without the passes: each texel's sun ray marched step by step to the end of the
/// grid, in double precision, reading the grid as the first pass does. Ties go to the nearer ground.
auto march_sun_shadow(const terrain_sun_shadow_frame& frame, const std::vector<float>& grid) -> std::vector<shadow_texel>
{
    const int width = int(frame.swept.x);
    const int height = int(frame.swept.y);
    std::vector<shadow_texel> result(get_swept_count(frame));
    for(int y = 0; y < height; ++y)
    {
        for(int x = 0; x < width; ++x)
        {
            double best = TERRAIN_SUN_SHADOW_NONE;
            double best_distance = 0.0;
            for(float steps = TERRAIN_SUN_SHADOW_START; steps < float(width); steps += 1.0f)
            {
                const float ahead = read_grid_ahead(frame, grid, x, y, steps);
                const double shadow = double(ahead) - double(steps) * double(frame.step_drop);
                if(ahead > TERRAIN_SUN_SHADOW_KNOWN && shadow > best)
                {
                    best = shadow;
                    best_distance = double(steps) * double(frame.step_length);
                }
            }
            result[size_t(y) * width + x] = {float(std::max(best, double(TERRAIN_SUN_SHADOW_NONE))), float(best_distance)};
        }
    }
    return result;
}

/// How far the sweep may stray from the march at @p value under grid heights up to @p highest: each pass rounds to
/// a half float once, by at most a step of the largest value it carries when the device rounds toward zero.
auto get_sweep_tolerance(const terrain_sun_shadow_frame& frame, float value, float highest) -> float
{
    return float(frame.pass_count) * get_half_step(std::max(std::abs(value), highest));
}

/// How much of the sun the map @p map of @p frame leaves world point @p world, as terrain_sun_shadow.sh's
/// TerrainSunShadow reads it from the reader's parameters, the map read at the nearest texel.
auto read_sun_shadow(const terrain_sun_shadow_frame& frame, const std::vector<shadow_texel>& map, const math::vec3& world) -> float
{
    const auto params = get_terrain_sun_shadow_reader_params(frame);
    const math::vec2 xz(world.x, world.z);
    const math::vec2 uv(math::dot(math::vec2(params[0]), xz) + params[0].z, math::dot(math::vec2(params[1]), xz) + params[1].z);
    if(uv.x < 0.0f || uv.y < 0.0f || uv.x > params[0].w || uv.y > params[1].w)
    {
        return 1.0f;
    }
    const auto x = std::min(uint32_t(uv.x * float(frame.size.x)), frame.swept.x - 1u);
    const auto y = std::min(uint32_t(uv.y * float(frame.size.y)), frame.swept.y - 1u);
    const shadow_texel& texel = map[size_t(y) * frame.swept.x + x];
    if(texel.height < TERRAIN_SUN_SHADOW_KNOWN)
    {
        return 1.0f;
    }
    const float width = std::max(texel.distance * params[2].y, params[2].z);
    return std::clamp(0.5f + (world.y - params[2].x - texel.height + params[2].w) / width, 0.0f, 1.0f);
}

/// The world x and z of map texel (@p x, @p y)'s centre: @p frame's rows inverted.
auto get_map_texel_world(const terrain_sun_shadow_frame& frame, uint32_t x, uint32_t y) -> math::vec2
{
    // u = a x + b z + c, v = d x + e z + f: solved for x and z.
    const double a = frame.rows[0].x;
    const double b = frame.rows[0].y;
    const double d = frame.rows[1].x;
    const double e = frame.rows[1].y;
    const double u = (double(x) + 0.5) / frame.size.x - frame.rows[0].z;
    const double v = (double(y) + 0.5) / frame.size.y - frame.rows[1].z;
    const double determinant = a * e - b * d;
    return {float((u * e - b * v) / determinant), float((a * v - d * u) / determinant)};
}

/// The unit direction toward a sun at @p azimuth degrees from +x toward +z across the ground, @p elevation degrees up.
auto make_sun(float azimuth, float elevation) -> math::vec3
{
    const float a = math::radians(azimuth);
    const float e = math::radians(elevation);
    return {std::cos(a) * std::cos(e), std::sin(e), std::sin(a) * std::cos(e)};
}

/// The world x and z of the centre of texel (@p x, @p y) of @p frame.
auto get_texel_centre(const terrain_sun_shadow_frame& frame, float x, float y) -> math::vec2
{
    // Row 0 is at the box's +z edge.
    return {frame.bounds.min.x + (x + 0.5f) * frame.texel, frame.bounds.max.z - (y + 0.5f) * frame.texel};
}

/// The coordinates @p rows give world @p xz.
auto get_rows_uv(const std::array<math::vec3, 2>& rows, const math::vec2& xz) -> math::vec2
{
    return {math::dot(math::vec2(rows[0]), xz) + rows[0].z, math::dot(math::vec2(rows[1]), xz) + rows[1].z};
}

void test_sun_shadow_frame()
{
    const math::bbox box(1000.0f, -20.0f, -3000.0f, 1100.0f, 180.0f, -2940.0f);
    const auto frame = make_terrain_sun_shadow_frame(box, make_sun(30.0f, 25.0f), 64);
    require(frame.has_value(), "a box with an extent has a frame");
    check_near(frame->texel, 100.0f / 64.0f, 1.0e-5f, "square texels: the longer side over the resolution");
    check(frame->grid_size == math::uvec2(64u, 39u), "the shorter side takes the texels it needs");
    check(frame->size == math::uvec2(64u, 103u), "the map has room for the rows of a sun in any direction");
    check(frame->bounds.min.x <= box.min.x && frame->bounds.max.x >= box.max.x && frame->bounds.min.z <= box.min.z &&
              frame->bounds.max.z >= box.max.z,
          "the grid covers the casters");
    check_near(frame->base, 80.0f, 0.0f, "shadow heights are measured from the middle of the casters' heights");
    check(!make_terrain_sun_shadow_frame(math::bbox(0.0f, 0.0f, 0.0f, 0.0f, 10.0f, 50.0f), make_sun(0.0f, 30.0f), 64),
          "a box without an extent has no map");
    check(!make_terrain_sun_shadow_frame(box, make_sun(0.0f, 30.0f), 0), "nor does a resolution of 0");

    // The project's settings: the largest pass budget builds a map of the largest size in one frame under any sun, and
    // values a settings file edited by hand holds outside the choices read as the defaults or the nearest bound.
    using terrain_settings = unravel::settings::graphics_settings::terrain_settings;
    uint32_t most_passes = 0;
    for(const float elevation : {0.5f, 10.0f, 45.0f, 89.0f})
    {
        for(const float azimuth : {0.0f, 30.0f, 45.0f, 90.0f, 200.0f})
        {
            const auto largest = make_terrain_sun_shadow_frame(math::bbox(0.0f, -20.0f, 0.0f, 8192.0f, 180.0f, 6000.0f),
                                                               make_sun(azimuth, elevation),
                                                               uint32_t(terrain_settings::sun_shadow_size::size_2048));
            most_passes = std::max(most_passes, largest ? largest->pass_count : 0u);
        }
    }
    check(most_passes > 1 && most_passes <= terrain_settings::max_sun_shadow_passes_per_frame,
          "the largest pass budget builds a 2048 map in one frame: " + std::to_string(most_passes) + " passes");
    // Over a long narrow box a sun across it takes fewer passes than one along it; both know the most.
    const math::bbox narrow(0.0f, -20.0f, 0.0f, 8192.0f, 180.0f, 1200.0f);
    const auto along = make_terrain_sun_shadow_frame(narrow, make_sun(0.0f, 20.0f), 2048);
    const auto across = make_terrain_sun_shadow_frame(narrow, make_sun(90.0f, 20.0f), 2048);
    require(along.has_value() && across.has_value(), "frames over a narrow box");
    check(along->is_major_x && !across->is_major_x && along->pass_count == along->most_pass_count &&
              across->pass_count < across->most_pass_count && along->most_pass_count == across->most_pass_count,
          "a sun across a narrow box takes fewer passes than one along it, and each frame knows the most");
    terrain_settings sun_settings;
    check(sun_settings.get_sun_shadow_resolution() == 2048 &&
              sun_settings.get_sun_shadow_passes_per_frame() == terrain_settings::max_sun_shadow_passes_per_frame,
          "a project starts with a 2048 map built in one frame");
    sun_settings.sun_shadows = terrain_settings::sun_shadow_size::off;
    check(sun_settings.get_sun_shadow_resolution() == 0, "off is no map");
    sun_settings.sun_shadows = static_cast<terrain_settings::sun_shadow_size>(777);
    sun_settings.sun_shadow_passes_per_frame = 0;
    check(sun_settings.get_sun_shadow_resolution() == 2048 && sun_settings.get_sun_shadow_passes_per_frame() == 1,
          "a size that is none of the choices reads as the default, a budget of 0 as one pass");
    sun_settings.sun_shadow_passes_per_frame = 100;
    check(sun_settings.get_sun_shadow_passes_per_frame() == terrain_settings::max_sun_shadow_passes_per_frame,
          "and a budget past the most as the most");

    // Grid texel centres and corners land where the grid's rows say, row 0 at the box's +z edge.
    for(const math::vec2 texel : {math::vec2(0.0f), math::vec2(63.0f, 38.0f), math::vec2(17.0f, 5.0f)})
    {
        const math::vec2 uv = get_rows_uv(frame->grid_rows, get_texel_centre(*frame, texel.x, texel.y));
        const math::vec2 expected = (texel + 0.5f) / math::vec2(frame->grid_size);
        check(math::all(math::lessThan(math::abs(uv - expected), math::vec2(1.0e-4f))),
              "grid texel " + std::to_string(int(texel.x)) + "," + std::to_string(int(texel.y)) + " maps to its centre");
    }
    const math::vec2 corner = get_rows_uv(frame->grid_rows, math::vec2(frame->bounds.min.x, frame->bounds.max.z));
    check(math::all(math::lessThan(math::abs(corner), math::vec2(1.0e-4f))), "the box's -x, +z corner is the grid's origin");

    // The camera that draws the grid puts each texel's centre at its pixel's centre.
    const camera grid_camera = make_terrain_sun_shadow_camera(*frame);
    const math::vec2 centre = get_texel_centre(*frame, 17.0f, 5.0f);
    const math::vec4 clip = grid_camera.get_view_projection().get_matrix() * math::vec4(centre.x, 50.0f, centre.y, 1.0f);
    const math::vec2 pixel((clip.x * 0.5f + 0.5f) * float(frame->grid_size.x), (0.5f - clip.y * 0.5f) * float(frame->grid_size.y));
    check(math::all(math::lessThan(math::abs(pixel - math::vec2(17.5f, 5.5f)), math::vec2(1.0e-3f))),
          "the grid's camera draws a texel's centre at its pixel's centre");
    check_near(clip.z * frame->grid_depth.x + frame->grid_depth.y, 50.0f - frame->base, 1.0e-3f,
               "the grid's depth decodes to the height above the base");

    // A step goes toward the sun along a map row: one texel along it, as far across the ground as step_length says,
    // and the box's corners land in the rows the sun fills.
    for(const float azimuth : {0.0f, 30.0f, 45.0f, 100.0f, 180.0f, 200.0f, 270.0f, 315.0f})
    {
        const auto turned = make_terrain_sun_shadow_frame(box, make_sun(azimuth, 25.0f), 64);
        require(turned.has_value(), "the frame of a turned sun");
        const std::string where = "sun at azimuth " + std::to_string(int(azimuth));
        const math::vec2 heading = math::normalize(math::vec2(turned->sun.x, turned->sun.z));
        const math::vec2 from = get_texel_centre(*turned, 20.0f, 20.0f);
        const math::vec2 to = from + heading * turned->step_length;
        const math::vec2 moved = (get_rows_uv(turned->rows, to) - get_rows_uv(turned->rows, from)) * math::vec2(turned->size);
        check(math::all(math::lessThan(math::abs(moved - math::vec2(turned->direction, 0.0f)), math::vec2(1.0e-3f))),
              where + ": a step goes one texel toward the sun along its row");
        const math::vec2 grid_moved = (get_rows_uv(turned->grid_rows, to) - get_rows_uv(turned->grid_rows, from)) * math::vec2(turned->grid_size);
        const math::vec2 expected_grid = turned->is_major_x ? math::vec2(turned->direction, turned->direction * turned->shear)
                                                            : math::vec2(turned->direction * turned->shear, turned->direction);
        check(math::all(math::lessThan(math::abs(grid_moved - expected_grid), math::vec2(1.0e-3f))),
              where + ": a step is one grid texel along the major axis and the shear across it");
        const float tan_elevation = turned->sun.y / math::length(math::vec2(turned->sun.x, turned->sun.z));
        check_near(turned->step_drop, turned->step_length * tan_elevation, 1.0e-4f, where + ": the sun ray falls by its slope");
        bool are_corners_swept = true;
        for(const math::vec2 world : {math::vec2(turned->bounds.min.x, turned->bounds.min.z),
                                      math::vec2(turned->bounds.min.x, turned->bounds.max.z),
                                      math::vec2(turned->bounds.max.x, turned->bounds.min.z),
                                      math::vec2(turned->bounds.max.x, turned->bounds.max.z)})
        {
            const math::vec2 texels = get_rows_uv(turned->rows, world) * math::vec2(turned->size);
            are_corners_swept = are_corners_swept && texels.x >= -1.0e-3f && texels.y >= -1.0e-3f &&
                                texels.x <= float(turned->swept.x) + 1.0e-3f && texels.y <= float(turned->swept.y) + 1.0e-3f;
        }
        check(are_corners_swept && turned->swept.x <= turned->size.x && turned->swept.y <= turned->size.y,
              where + ": the grid's corners lie in the rows the sun fills, inside the map");
        const uint32_t reach = turned->swept.x - 1u;
        const auto last = get_terrain_sun_shadow_pass(*turned, turned->pass_count - 1u);
        const float radix = float(TERRAIN_SUN_SHADOW_RADIX);
        check(TERRAIN_SUN_SHADOW_START + radix * last.steps - 1.0f >= float(reach) &&
                  (turned->pass_count < 2 || TERRAIN_SUN_SHADOW_START + last.steps - 1.0f < float(reach)),
              where + ": the passes reach the far end of a row, and no pass more");
        const bool is_along_longer = turned->is_major_x == (turned->grid_size.x >= turned->grid_size.y);
        check(turned->pass_count <= turned->most_pass_count &&
                  (!is_along_longer || turned->pass_count == turned->most_pass_count),
              where + ": no sun takes more passes over the grid than one along its longer side");
        bool are_texels_mapped = true;
        for(const math::uvec2 texel : {math::uvec2(3u, 7u), math::uvec2(turned->swept.x - 2u, turned->swept.y / 2u)})
        {
            // The map texel's world point lies on the grid where the first pass reads its ray: map y less the row
            // offset plus the shear times map x, across the major axis.
            const math::vec2 world = get_map_texel_world(*turned, texel.x, texel.y);
            const math::vec2 grid = get_rows_uv(turned->grid_rows, world) * math::vec2(turned->grid_size);
            const float along = turned->is_major_x ? grid.x : grid.y;
            const float across = turned->is_major_x ? grid.y : grid.x;
            const float expected_across = float(texel.y) + 0.5f - turned->row_offset + turned->shear * (float(texel.x) + 0.5f);
            are_texels_mapped = are_texels_mapped && std::abs(along - (float(texel.x) + 0.5f)) < 1.0e-3f &&
                                std::abs(across - expected_across) < 1.0e-3f;
        }
        check(are_texels_mapped, where + ": a map texel's world point lies on the grid where the first pass reads its ray");
    }
    const auto first = get_terrain_sun_shadow_pass(*frame, 0);
    const auto third = get_terrain_sun_shadow_pass(*frame, 3);
    check(first.steps == TERRAIN_SUN_SHADOW_START && third.steps == 16.0f, "the first pass starts ahead, each after it strides farther");
    check_near(third.drop, 16.0f * frame->step_drop, 1.0e-5f, "a pass's drop is its stride's fall");
    check_near(third.distance, 16.0f * frame->step_length, 1.0e-5f, "and its distance the stride's length across the ground");

    // The sun's elevation stays between its least and its most.
    const math::vec3 under = round_terrain_sun_direction(math::vec3(1.0f, -0.5f, 0.0f));
    check_near(std::asin(under.y), TERRAIN_SUN_SHADOW_MIN_ELEVATION, 1.0e-5f, "a sun below the horizon is built just above it");
    const math::vec3 overhead = round_terrain_sun_direction(math::vec3(0.0f, 1.0f, 0.0f));
    check_near(std::asin(overhead.y), TERRAIN_SUN_SHADOW_MAX_ELEVATION, 1.0e-3f, "a sun overhead is built just below it");
    check(std::isfinite(round_terrain_sun_direction(math::vec3(0.0f)).x), "a zero direction is overhead");
}

void test_sun_shadow_key()
{
    std::vector<terrain_sun_shadow_caster> casters = {{11u, math::vec3(0.0f), math::bbox()},
                                                       {22u, math::vec3(500.0f, 0.0f, 0.0f), math::bbox()}};
    const uint64_t grid = make_terrain_sun_shadow_grid_key(casters, 1024);
    std::vector<terrain_sun_shadow_caster> swapped = {casters[1], casters[0]};
    check_eq(make_terrain_sun_shadow_grid_key(swapped, 1024), grid, "the casters' order does not count");
    auto rebaked = casters;
    rebaked[1].data_key = 23u;
    check(make_terrain_sun_shadow_grid_key(rebaked, 1024) != grid, "a new bake makes a new grid");
    auto moved = casters;
    moved[0].origin.x += 0.5f;
    check(make_terrain_sun_shadow_grid_key(moved, 1024) != grid, "so does a moved terrain");
    check(make_terrain_sun_shadow_grid_key(casters, 2048) != grid, "and another resolution");

    // The height grid sees a far canopy from far past its square: every crown there stands at its full height, and
    // every cell with plants can hold crowns.
    const math::vec2 corner(-3072.0f, -3072.0f);
    const float square = 8192.0f;
    const math::vec3 eye = get_terrain_sun_shadow_canopy_eye(corner);
    for(const math::vec3 point : {math::vec3(corner.x, 0.0f, corner.y), math::vec3(corner.x + square, 2000.0f, corner.y + square)})
    {
        const float distance = math::distance(eye, point);
        check_near(get_foliage_far_canopy_weight(60000.0f, 40000.0f, 0.0f, 1.0f, distance), 1.0f, 1.0e-6f,
                   "a crown with a long reach and no max distance stands whole from the grid's eye");
        check_near(get_foliage_far_canopy_weight(60000.0f, 40000.0f, 5000.0f, 1.0f, distance), 1.0f, 1.0e-6f,
                   "and one with a max distance");
    }
    foliage_far_canopy_cover cover;
    const size_t cells = size_t(FOLIAGE_FAR_CANOPY_COVER) * FOLIAGE_FAR_CANOPY_COVER;
    cover.start.assign(cells, std::numeric_limits<float>::infinity());
    cover.cap.assign(cells, std::numeric_limits<float>::infinity());
    cover.corner = corner;
    cover.size = square;
    cover.start[0] = 60000.0f;
    const float cell = square / float(FOLIAGE_FAR_CANOPY_COVER);
    const math::bbox planted(corner.x + 1.0f, 0.0f, corner.y + 1.0f, corner.x + cell - 1.0f, 10.0f, corner.y + cell - 1.0f);
    const math::bbox bare(corner.x + 5.0f * cell, 0.0f, corner.y + 5.0f * cell, corner.x + 6.0f * cell, 10.0f, corner.y + 6.0f * cell);
    check(can_show_foliage_far_canopy(cover, planted, eye, 1.0f) && !can_show_foliage_far_canopy(cover, bare, eye, 1.0f),
          "from the grid's eye a cell with plants holds crowns, one without none");
    const uint64_t forested = make_terrain_sun_shadow_grid_key(casters, 1024, 77u);
    check(forested != grid && make_terrain_sun_shadow_grid_key(swapped, 1024, 77u) == forested &&
              make_terrain_sun_shadow_grid_key(casters, 1024, 78u) != forested,
          "a far canopy casting with the terrains makes another grid, and another canopy another again");

    // A sun on the rounding grid, turned by a tenth of a step and by a step and a half.
    const math::vec3 sun = round_terrain_sun_direction(make_sun(40.0f, 20.0f));
    const uint64_t key = make_terrain_sun_shadow_key(grid, sun);
    const auto turned = [&](float steps)
    {
        const math::vec3 axis(0.0f, 1.0f, 0.0f);
        return math::vec3(math::rotate(math::mat4(1.0f), steps * TERRAIN_SUN_SHADOW_SUN_STEP, axis) * math::vec4(sun, 0.0f));
    };
    check_eq(make_terrain_sun_shadow_key(grid, round_terrain_sun_direction(turned(0.1f))), key, "a turn below the step keeps the map");
    check(make_terrain_sun_shadow_key(grid, round_terrain_sun_direction(turned(1.5f))) != key, "a larger one builds it again");
    check(make_terrain_sun_shadow_key(make_terrain_sun_shadow_grid_key(rebaked, 1024), sun) != key, "a new grid builds it again");
}

void test_sun_shadow_needs_a_caster()
{
    scene scn("terrain_sun_shadow_test");
    terrain_renderer renderer;
    const terrain_sun_shadow::settings config{256, 0};
    terrain_sun_shadow shadow;
    shadow.update(*scn.registry, renderer, make_sun(0.0f, 30.0f), config);
    check(shadow.get_map() == nullptr && shadow.get_texture_bytes() == 0, "a scene without a terrain has no map and no texture");
    check(shadow.get_status() == terrain_sun_shadow::status::no_casters, "and says no terrain casts shadows");

    auto entity = scn.create_entity("Terrain");
    auto& terrain = entity.emplace<terrain_component>();
    terrain.set_layout(make_small_layout());
    terrain.set_data(bake_terrain(make_hills_input()));
    terrain.casts_shadows = false;
    terrain_sun_shadow other;
    other.update(*scn.registry, renderer, make_sun(0.0f, 30.0f), config);
    check(other.get_map() == nullptr && other.get_texture_bytes() == 0 && other.get_status() == terrain_sun_shadow::status::no_casters,
          "nor one whose terrain casts no shadows");

    // A terrain that casts shadows but was never baked has no map coming; one whose bake's data has not arrived has.
    terrain.casts_shadows = true;
    terrain.set_data(nullptr);
    terrain_sun_shadow unbaked;
    unbaked.update(*scn.registry, renderer, make_sun(0.0f, 30.0f), config);
    check(unbaked.get_status() == terrain_sun_shadow::status::no_casters, "a terrain never baked casts nothing yet");
    terrain.set_bake_key(42u);
    terrain_sun_shadow waiting;
    waiting.update(*scn.registry, renderer, make_sun(0.0f, 30.0f), config);
    check(waiting.get_map() == nullptr && waiting.get_texture_bytes() == 0 && waiting.get_status() == terrain_sun_shadow::status::building,
          "a terrain still loading its data has its map on the way, and no texture yet");

    // Beside a terrain that has its data, one still loading holds the map back: no textures are made for half of it.
    auto loaded = scn.create_entity("Loaded");
    auto& loaded_terrain = loaded.emplace<terrain_component>();
    loaded_terrain.set_layout(make_small_layout());
    loaded_terrain.set_data(bake_terrain(make_hills_input()));
    terrain_sun_shadow held;
    held.update(*scn.registry, renderer, make_sun(0.0f, 30.0f), config);
    check(held.get_map() == nullptr && held.get_texture_bytes() == 0 && held.get_status() == terrain_sun_shadow::status::building,
          "a map waits for every terrain that casts into it");

    // A resolution of 0 (the project's settings turn the map off) builds nothing over terrains that cast shadows.
    terrain_sun_shadow off;
    off.update(*scn.registry, renderer, make_sun(0.0f, 30.0f), {});
    check(off.get_map() == nullptr && off.get_texture_bytes() == 0 && off.get_status() == terrain_sun_shadow::status::off,
          "a map turned off is not built and says so");
    scn.unload();
}

/// A grid of @p frame's size whose heights @p height(x, y) gives, in metres above the base.
template<typename F>
auto make_grid(const terrain_sun_shadow_frame& frame, F height) -> std::vector<float>
{
    std::vector<float> grid(size_t(frame.grid_size.x) * frame.grid_size.y);
    for(uint32_t y = 0; y < frame.grid_size.y; ++y)
    {
        for(uint32_t x = 0; x < frame.grid_size.x; ++x)
        {
            grid[size_t(y) * frame.grid_size.x + x] = height(x, y);
        }
    }
    return grid;
}

void test_sun_shadow_ridge()
{
    // A wall 300 m high across the grid at column 220, flat ground around it, the sun along +x at 20 degrees: the
    // ground short of the wall lies in its shadow for 300 / tan(20) = 824 m, its shadow height falling 0.364 m a metre.
    const math::bbox box(0.0f, 0.0f, 0.0f, 2048.0f, 300.0f, 512.0f);
    const auto frame = make_terrain_sun_shadow_frame(box, make_sun(0.0f, 20.0f), 256);
    require(frame.has_value() && frame->is_major_x && frame->direction == 1.0f && frame->shear == 0.0f,
            "the sun along +x sweeps along the grid's rows");
    const uint32_t wall = 220;
    const auto grid = make_grid(*frame,
                                [&](uint32_t x, uint32_t)
                                {
                                    return x == wall ? 300.0f : 0.0f;
                                });
    const auto map = sweep_sun_shadow(*frame, grid);
    const float tan_elevation = frame->sun.y / std::sqrt(frame->sun.x * frame->sun.x + frame->sun.z * frame->sun.z);
    const float shadow_length = 300.0f / tan_elevation;
    size_t wrong = 0;
    float last_shadowed = 0.0f;
    const uint32_t row = frame->grid_size.y / 2;
    for(uint32_t x = 0; x < wall; ++x)
    {
        const shadow_texel& texel = map[size_t(row) * frame->swept.x + x];
        const float distance = float(wall - x) * frame->texel;
        if(distance < TERRAIN_SUN_SHADOW_START * frame->step_length)
        {
            continue;
        }
        // The wall sets the height while it rises above the ground's.
        const float expected = 300.0f - distance * tan_elevation;
        if(expected > 0.0f)
        {
            wrong += std::abs(texel.height - expected) > get_sweep_tolerance(*frame, expected, 300.0f) ? 1u : 0u;
            wrong += std::abs(texel.distance - distance) > get_half_step(distance) ? 1u : 0u;
        }
        if(texel.height > 0.0f)
        {
            last_shadowed = std::max(last_shadowed, distance);
        }
    }
    check_eq(wrong, 0u, "the wall's shadow height falls by the sun's slope, the distance to it as far as it is");
    check(std::abs(last_shadowed - shadow_length) <= frame->texel,
          "the shadow is as long as the analytic one within a texel: " + std::to_string(last_shadowed) + " m against " +
              std::to_string(shadow_length) + " m");
    const shadow_texel& beyond = map[size_t(row) * frame->swept.x + wall + 10];
    check(beyond.height < 0.0f, "the ground past the wall, toward the sun, has nothing rising above it");
}

void test_sun_shadow_sweep_matches_a_march()
{
    // Hills with a one-texel ridge and a hole, 300 m high, under suns of every quarter, low and high.
    const math::bbox box(-500.0f, 0.0f, 200.0f, 1000.0f, 300.0f, 1100.0f);
    size_t texels = 0;
    size_t wrong_heights = 0;
    size_t wrong_distances = 0;
    float worst = 0.0f;
    for(const float azimuth : {10.0f, 45.0f, 120.0f, 200.0f, 290.0f})
    {
        for(const float elevation : {4.0f, 18.0f, 50.0f})
        {
            const auto frame = make_terrain_sun_shadow_frame(box, make_sun(azimuth, elevation), 96);
            require(frame.has_value(), "the frame over the hills");
            const auto grid = make_grid(*frame,
                                        [&](uint32_t x, uint32_t y)
                                        {
                                            if(x > 40 && x < 46 && y > 20 && y < 30)
                                            {
                                                return TERRAIN_SUN_SHADOW_NONE;
                                            }
                                            const float hills = 120.0f + 90.0f * std::sin(float(x) * 0.13f) * std::cos(float(y) * 0.17f);
                                            const float ridge = x == 60 ? 160.0f : 0.0f;
                                            return std::min(hills + ridge + 0.37f * float((x * 7 + y * 13) % 11), 300.0f);
                                        });
            const auto marched = march_sun_shadow(*frame, grid);
            for(const half_rounding rounding : {half_rounding::nearest, half_rounding::toward_zero})
            {
            const auto swept = sweep_sun_shadow(*frame, grid, rounding);
            for(size_t index = 0; index < swept.size(); ++index)
            {
                const shadow_texel& sweep = swept[index];
                const shadow_texel& march = marched[index];
                if(sweep.height <= TERRAIN_SUN_SHADOW_KNOWN && march.height <= TERRAIN_SUN_SHADOW_KNOWN)
                {
                    continue;
                }
                ++texels;
                const float miss = std::abs(sweep.height - march.height);
                const float tolerance = get_sweep_tolerance(*frame, march.height, 300.0f);
                if(miss > tolerance)
                {
                    ++wrong_heights;
                    worst = std::max(worst, miss);
                }
                // L names ground that gives the S found: that many steps ahead along the texel's ray.
                if(sweep.height > TERRAIN_SUN_SHADOW_KNOWN)
                {
                    const int x = int(index % frame->swept.x);
                    const int y = int(index / frame->swept.x);
                    const float steps = std::round(sweep.distance / frame->step_length);
                    const float named = read_grid_ahead(*frame, grid, x, y, steps) - steps * frame->step_drop;
                    wrong_distances += std::abs(named - sweep.height) > 2.0f * tolerance ? 1u : 0u;
                }
            }
            }
        }
    }
    check(texels > 10000, "the hills give texels to compare");
    check_eq(wrong_heights, 0u, "the sweep's shadow heights are the march's up to the passes' rounding, either way, worst miss " +
                                    std::to_string(worst) + " m");
    check_eq(wrong_distances, 0u, "and the distance each holds names ground that casts that height");
}

void test_sun_shadow_wall_under_turned_suns()
{
    // A wall 200 m high across the grid's minor axis for each sun, flat ground around it: a point whose ray toward
    // the sun meets the wall after d metres across the ground is in its shadow below 200 - d tan(e), measured in the
    // world from the point the map's rows give its texel.
    const math::bbox box(-300.0f, 0.0f, 400.0f, 900.0f, 200.0f, 1300.0f);
    for(const float azimuth : {120.0f, 200.0f, 290.0f, 20.0f})
    {
        const auto frame = make_terrain_sun_shadow_frame(box, make_sun(azimuth, 15.0f), 128);
        require(frame.has_value(), "the frame of a turned sun");
        const std::string where = "sun at azimuth " + std::to_string(int(azimuth));
        const uint32_t wall = (frame->is_major_x ? frame->grid_size.x : frame->grid_size.y) / 2u;
        const auto grid = make_grid(*frame,
                                    [&](uint32_t x, uint32_t y)
                                    {
                                        return (frame->is_major_x ? x : y) == wall ? 200.0f : 0.0f;
                                    });
        const auto map = sweep_sun_shadow(*frame, grid);
        const math::vec2 heading = math::normalize(math::vec2(frame->sun.x, frame->sun.z));
        const float tan_elevation = frame->sun.y / math::length(math::vec2(frame->sun.x, frame->sun.z));
        size_t compared = 0;
        size_t wrong = 0;
        for(uint32_t y = 0; y < frame->swept.y; ++y)
        {
            for(uint32_t x = 0; x < frame->swept.x; ++x)
            {
                const math::vec2 world = get_map_texel_world(*frame, x, y);
                const math::vec2 grid_point = get_rows_uv(frame->grid_rows, world) * math::vec2(frame->grid_size);
                const bool is_on_grid = grid_point.x >= 1.0f && grid_point.y >= 1.0f && grid_point.x <= float(frame->grid_size.x) - 1.0f &&
                                        grid_point.y <= float(frame->grid_size.y) - 1.0f;
                // Metres across the ground from the point to the wall's centre line along the sun's heading.
                const float major = frame->is_major_x ? grid_point.x : grid_point.y;
                const float texels_to_wall = (float(wall) + 0.5f - major) * frame->direction;
                const float heading_major = std::abs(frame->is_major_x ? heading.x : heading.y);
                const float metres = texels_to_wall * frame->texel / heading_major;
                // Where the ray meets the wall across the major axis: inside the grid, or it leaves the grid first.
                const float minor = frame->is_major_x ? grid_point.y : grid_point.x;
                const float minor_at_wall = minor + frame->shear * texels_to_wall * frame->direction;
                const float minor_size = float(frame->is_major_x ? frame->grid_size.y : frame->grid_size.x);
                const bool meets_wall = minor_at_wall >= 1.0f && minor_at_wall <= minor_size - 1.0f;
                if(!is_on_grid || !meets_wall || texels_to_wall < TERRAIN_SUN_SHADOW_START + 0.5f)
                {
                    continue;
                }
                const float expected = 200.0f - metres * tan_elevation;
                if(expected <= 0.0f)
                {
                    continue;
                }
                ++compared;
                const float height = map[size_t(y) * frame->swept.x + x].height;
                wrong += std::abs(height - expected) > get_sweep_tolerance(*frame, expected, 200.0f) ? 1u : 0u;
            }
        }
        check(compared > 500, where + ": the wall shadows texels to compare");
        check_eq(wrong, 0u, where + ": the wall's shadow height at each texel's world point falls by the sun's slope from the wall");
    }
}

void test_sun_shadow_reader()
{
    // Flat ground at the top and at the foot of 3 km of terrain heights, where the half floats the map stores are
    // coarsest, under low suns, a high one and the highest the map is built for: lit, whichever way the device rounds.
    const math::bbox box(0.0f, 0.0f, 0.0f, 4096.0f, 3000.0f, 4096.0f);
    for(const float ground : {3000.0f, 0.0f, 1700.0f})
    {
        for(const math::vec3 sun : {make_sun(30.0f, 0.5f), make_sun(200.0f, 1.0f), make_sun(300.0f, 3.0f), make_sun(30.0f, 60.0f),
                                    math::vec3(0.0f, 1.0f, 0.0f)})
        {
            const auto frame = make_terrain_sun_shadow_frame(box, sun, 256);
            require(frame.has_value(), "the frame over flat ground");
            const auto grid = make_grid(*frame,
                                        [&](uint32_t, uint32_t)
                                        {
                                            return ground - frame->base;
                                        });
            for(const half_rounding rounding : {half_rounding::nearest, half_rounding::toward_zero})
            {
                const auto map = sweep_sun_shadow(*frame, grid, rounding);
                float darkest = 1.0f;
                for(const math::vec2 point : {math::vec2(1000.0f, 1000.0f), math::vec2(2048.0f, 2500.0f), math::vec2(3100.0f, 600.0f)})
                {
                    darkest = std::min(darkest, read_sun_shadow(*frame, map, math::vec3(point.x, ground, point.y)));
                }
                check_near(darkest,
                           1.0f,
                           0.0f,
                           "flat ground " + std::to_string(int(ground)) + " m up is lit under a sun " +
                               std::to_string(std::asin(frame->sun.y) * 57.2958f) + " degrees up, rounding " +
                               (rounding == half_rounding::nearest ? "to the nearest" : "toward zero"));
            }
        }
    }

    // A point past the texels the passes wrote reads lit, whatever an earlier build left there.
    const auto frame = make_terrain_sun_shadow_frame(math::bbox(0.0f, 0.0f, 0.0f, 512.0f, 100.0f, 512.0f), make_sun(0.0f, 20.0f), 64);
    require(frame.has_value() && frame->swept.y < frame->size.y, "a sun along x fills fewer rows than the map has");
    const auto params = get_terrain_sun_shadow_reader_params(*frame);
    check_near(params[0].w, float(frame->swept.x) / float(frame->size.x), 1.0e-6f, "the readers stop at the last column a pass wrote");
    check_near(params[1].w, float(frame->swept.y) / float(frame->size.y), 1.0e-6f, "and at its last row");
    std::vector<shadow_texel> dark(get_swept_count(*frame), shadow_texel{1000.0f, 50.0f});
    check_near(read_sun_shadow(*frame, dark, math::vec3(256.0f, 0.0f, 256.0f)), 0.0f, 0.0f, "a point on the map below S is in shadow");
    check_near(read_sun_shadow(*frame, dark, math::vec3(256.0f, 0.0f, -300.0f)), 1.0f, 0.0f,
               "a point past the rows the passes wrote is lit");

    // Ground farther than a half float holds: the distance stays finite, at the farthest the map tells.
    const auto wide = make_terrain_sun_shadow_frame(math::bbox(0.0f, 0.0f, 0.0f, 200000.0f, 3000.0f, 1000.0f), make_sun(0.0f, 0.2f), 64);
    require(wide.has_value(), "the frame of terrains 200 km across");
    const auto wide_map = sweep_sun_shadow(*wide,
                                           make_grid(*wide,
                                                     [&](uint32_t x, uint32_t)
                                                     {
                                                         return x == 60 ? 3000.0f - wide->base : -wide->base;
                                                     }));
    const shadow_texel& far_texel = wide_map[0];
    check(std::isfinite(far_texel.distance) && far_texel.distance == round_to_half(TERRAIN_SUN_SHADOW_MAX_DISTANCE, half_rounding::nearest),
          "ground 187 km away is told as the farthest the map holds, " + std::to_string(far_texel.distance) + " m");
}

/// The source of shader @p path under engine_data/data/shaders; empty where the suite runs without the sources.
auto read_shader_source(const std::string& path) -> std::string
{
#if defined(ENGINE_DATA_DIR)
    std::ifstream stream(fs::path(ENGINE_DATA_DIR) / "data" / "shaders" / path);
    std::stringstream text;
    text << stream.rdbuf();
    return text.str();
#else
    (void)path;
    return {};
#endif
}

/// The number @p pattern's first group holds in @p source, or none.
auto find_shader_number(const std::string& source, const std::string& pattern) -> hpp::optional<float>
{
    std::smatch found;
    if(!std::regex_search(source, found, std::regex(pattern)))
    {
        return {};
    }
    return std::stof(found[1].str());
}

void test_sun_shadow_shader_constants()
{
    const std::string sweep = read_shader_source("terrain/fs_terrain_sun_shadow.eshader");
    const std::string reader = read_shader_source("terrain_sun_shadow.sh");
    if(sweep.empty() || reader.empty())
    {
        std::printf("the shader sources are not here: their constants are not compared\n");
        return;
    }
    const auto strides = find_shader_number(sweep, R"(strides < (\d+);)");
    check(strides && *strides == float(TERRAIN_SUN_SHADOW_RADIX), "the sweep reads TERRAIN_SUN_SHADOW_RADIX - 1 strides ahead");
    const auto none = find_shader_number(sweep, R"(#define SUN_SHADOW_NONE (-?[0-9.]+))");
    const auto known = find_shader_number(sweep, R"(#define SUN_SHADOW_KNOWN (-?[0-9.]+))");
    const auto farthest = find_shader_number(sweep, R"(#define SUN_SHADOW_MAX_DISTANCE (-?[0-9.]+))");
    const auto reader_known = find_shader_number(reader, R"(#define TERRAIN_SUN_SHADOW_KNOWN (-?[0-9.]+))");
    check(none && *none == TERRAIN_SUN_SHADOW_NONE, "the sweep's nothing-shadows height is TERRAIN_SUN_SHADOW_NONE");
    check(known && *known == TERRAIN_SUN_SHADOW_KNOWN && reader_known && *reader_known == TERRAIN_SUN_SHADOW_KNOWN,
          "the sweep and the reader tell known heights by TERRAIN_SUN_SHADOW_KNOWN");
    check(farthest && *farthest == TERRAIN_SUN_SHADOW_MAX_DISTANCE, "the sweep's farthest distance is TERRAIN_SUN_SHADOW_MAX_DISTANCE");
}

/// @p patch's error at its level: how far its ground drawn there lies from level 0 at most (0 at level 0).
auto get_patch_error(const terrain_draw& draw, const terrain_patch& patch) -> float
{
    const terrain_layout& layout = draw.data->layout;
    const uint32_t quads = patch.grid_quads << patch.level;
    uint32_t node_level = 0;
    while((terrain_layout::MIN_PATCH_QUADS << node_level) < quads)
    {
        ++node_level;
    }
    const uint32_t per_edge = layout.get_nodes_per_edge(node_level);
    const uint32_t node = layout.get_node_level_offset(node_level) + (patch.first_z / quads) * per_edge + patch.first_x / quads;
    return draw.data->tiles[patch.tile].get_node_error(layout, node, patch.level);
}

/// The least LOD distance of @p patch's ground.
auto get_patch_lod_distance(const terrain_draw& draw, const terrain_patch& patch) -> float
{
    const math::bbox box = terrain_renderer::get_patch_bounds(draw, patch);
    const math::vec2 nearest(std::clamp(draw.lod_camera.x, box.min.x, box.max.x), std::clamp(draw.lod_camera.z, box.min.z, box.max.z));
    return terrain_renderer::get_lod_distance(draw, nearest);
}

void test_selection_keeps_the_error_allowance()
{
    // Rolling hills with noise and a flattened pad: ground that errs at every coarser level.
    const auto data = bake_terrain(make_shaped_input());
    require(data && data->is_complete(), "the shaped terrain bakes");
    terrain_renderer renderer;
    size_t over = 0;
    size_t edges = 0;
    // The perspective allowances, then an orthographic view's half a metre at any distance.
    std::array<terrain_error_allowance, TEST_ERROR_ALLOWANCES.size() + 1> allowances{};
    std::copy(TEST_ERROR_ALLOWANCES.begin(), TEST_ERROR_ALLOWANCES.end(), allowances.begin());
    allowances.back().constant = 0.5f;
    std::array<size_t, TEST_ERROR_ALLOWANCES.size() + 1> patches{};
    for(size_t index = 0; index < allowances.size(); ++index)
    {
        const terrain_error_allowance& allowance = allowances[index];
        for(const uint32_t patch_quads : {16u, 32u})
        {
            terrain_draw draw;
            draw.data = data;
            draw.settings.patch_quads = patch_quads;
            draw.settings.detail_distance = 4.0f;
            for(const math::vec3 camera : {math::vec3(20.0f, 30.0f, 20.0f), math::vec3(96.0f, 60.0f, 64.0f), math::vec3(-150.0f, 80.0f, -40.0f)})
            {
                renderer.select(draw, camera, nullptr, allowance);
                const std::string where = "shaped, patch " + std::to_string(patch_quads) + ", allowance " +
                                          std::to_string(allowance.per_distance) + " + " + std::to_string(allowance.constant) +
                                          ", camera at " + std::to_string(int(camera.x)) + "," + std::to_string(int(camera.z));
                check_selection(draw, where);
                edges += check_patch_edges(draw, where);
                for(const auto& patch : draw.patches)
                {
                    const float allowed = allowance.per_distance * get_patch_lod_distance(draw, patch) + allowance.constant;
                    over += get_patch_error(draw, patch) > allowed + 1.0e-4f ? 1 : 0;
                }
                patches[index] += draw.patches.size();
            }
        }
    }
    check_eq(over, 0u, "every patch's ground lies within the view's allowance at its distance");
    check(edges > 0, "the views see levels meet");
    check(patches[0] > patches[1] && patches[1] > patches[2], "a tighter allowance draws more, smaller patches");
}

void test_ridge_refines_only_around_it()
{
    // A plane, and the same plane with a 20 m spike near one corner, seen from the far corner.
    terrain_bake_input flat;
    flat.layout = make_small_layout();
    flat.layout.tiles_x = 8;
    flat.layout.tiles_z = 8;
    terrain_area all;
    all.min = math::vec2(0.0f);
    all.max = flat.layout.get_size();
    flat.modifiers.push_back(std::make_shared<terrain_flatten_op>(all, 5.0f, terrain_height_blend::replace, 0.0f));
    terrain_bake_input spiked = flat;
    terrain_area spike;
    spike.min = math::vec2(40.0f, 40.0f);
    spike.max = math::vec2(41.0f, 41.0f);
    spiked.modifiers.push_back(std::make_shared<terrain_flatten_op>(spike, 25.0f, terrain_height_blend::replace, 0.0f));
    const auto plane = bake_terrain(flat);
    const auto pin = bake_terrain(spiked);
    require(plane && pin && plane->is_complete() && pin->is_complete(), "the plane and the spike bake");
    terrain_renderer renderer;
    const math::vec3 camera(480.0f, 20.0f, 480.0f);
    const auto choose = [&](const std::shared_ptr<terrain_data>& data)
    {
        terrain_draw draw;
        draw.data = data;
        draw.settings.patch_quads = 16;
        draw.settings.detail_distance = 4.0f;
        renderer.select(draw, camera, nullptr, TEST_ERROR_ALLOWANCES[1]);
        check_selection(draw, "spike or plane");
        check_patch_edges(draw, "spike or plane");
        return draw;
    };
    const terrain_draw flat_draw = choose(plane);
    const terrain_draw pin_draw = choose(pin);
    // The finest level drawn within 30 m of the spike, and the patches farther than 300 m from it.
    const auto finest_near = [](const terrain_draw& draw)
    {
        uint32_t finest = 99;
        for(const auto& patch : draw.patches)
        {
            const math::bbox box = terrain_renderer::get_patch_bounds(draw, patch);
            if(box.min.x <= 70.0f && box.max.x >= 10.0f && box.min.z <= 70.0f && box.max.z >= 10.0f)
            {
                finest = std::min(finest, patch.level);
            }
        }
        return finest;
    };
    const auto far_patches = [](const terrain_draw& draw)
    {
        std::vector<std::array<uint32_t, 5>> distant;
        for(const auto& patch : draw.patches)
        {
            const math::bbox box = terrain_renderer::get_patch_bounds(draw, patch);
            const float dx = std::max({box.min.x - 40.0f, 0.0f, 40.0f - box.max.x});
            const float dz = std::max({box.min.z - 40.0f, 0.0f, 40.0f - box.max.z});
            if(std::sqrt(dx * dx + dz * dz) > 300.0f)
            {
                distant.push_back({patch.tile, patch.level, patch.first_x, patch.first_z, patch.grid_quads});
            }
        }
        return distant;
    };
    check(finest_near(pin_draw) < finest_near(flat_draw),
          "the ground around the spike draws finer than the plane there, " + std::to_string(finest_near(pin_draw)) + " against " +
              std::to_string(finest_near(flat_draw)));
    const auto far_flat = far_patches(flat_draw);
    check(!far_flat.empty() && far_patches(pin_draw) == far_flat, "ground far from the spike draws as the plane does");
}

void test_view_allowance_and_shared_reaches()
{
    // A perspective view 1000 pixels high with a 90 degree field of view: two pixels are 4 mm a metre of distance.
    camera perspective;
    perspective.set_viewport_size({1000, 1000});
    perspective.set_fov(90.0f);
    const auto wide = terrain_renderer::get_view_error_allowance(perspective, 2.0f);
    check(std::abs(wide.per_distance - 0.004f) < 1.0e-6f && wide.constant == 0.0f,
          "a perspective view allows its pixels through its field of view, " + std::to_string(wide.per_distance));
    // An orthographic view 100 m high on 1000 pixels: two pixels are 0.2 m, with what it shows 70.7 m across from its
    // middle.
    camera flat;
    flat.set_projection_mode(projection_mode::orthographic);
    flat.set_viewport_size({1000, 1000});
    flat.set_orthographic_size(50.0f);
    const auto top = terrain_renderer::get_view_error_allowance(flat, 2.0f);
    check(std::abs(top.constant - 0.2f) < 1.0e-6f && top.per_distance == 0.0f && std::abs(top.view_extent - 70.7107f) < 1.0e-3f,
          "an orthographic view allows its pixels in metres, over what it shows");
    // Pitched 30 degrees down, it shows ground 2 m along it a metre of its height above that ground.
    const math::vec3 eye(0.0f, 100.0f, 0.0f);
    flat.look_at(eye, eye + math::vec3(0.0f, -0.5f, std::sqrt(0.75f)), math::vec3(0.0f, 1.0f, 0.0f));
    const auto pitched = terrain_renderer::get_view_error_allowance(flat, 2.0f);
    check(std::abs(pitched.view_depth_per_height - 2.0f) < 1.0e-3f && pitched.view_far == flat.get_far_clip(),
          "a pitched orthographic view measures its ground along it, " + std::to_string(pitched.view_depth_per_height));

    // Views whose allowances differ by a percent share their reaches; a doubled one has its own.
    const auto data = bake_terrain(make_shaped_input());
    require(data && data->is_complete(), "the shaped terrain bakes");
    terrain_renderer renderer;
    terrain_draw first;
    first.data = data;
    terrain_draw second = first;
    terrain_draw third = first;
    renderer.select(first, math::vec3(20.0f, 30.0f, 20.0f), nullptr, {0.002f, 0.0f});
    renderer.select(second, math::vec3(90.0f, 50.0f, 60.0f), nullptr, {0.00202f, 0.0f});
    renderer.select(third, math::vec3(20.0f, 30.0f, 20.0f), nullptr, {0.004f, 0.0f});
    check(first.reach_fields && first.reach_fields == second.reach_fields, "views a percent apart share their reaches");
    check(third.reach_fields && third.reach_fields != first.reach_fields, "a view allowing twice as much has its own");
}

void test_morph_share_matches_the_shader()
{
    const std::string source = read_shader_source("terrain/terrain.sh");
    if(source.empty())
    {
        std::printf("the shader source is not here: its morph share is not compared\n");
        return;
    }
    const auto share = find_shader_number(source, R"(#define TERRAIN_MORPH_SHARE ([0-9.]+))");
    check(share && *share == TERRAIN_MORPH_SHARE, "the vertex shader morphs over TERRAIN_MORPH_SHARE of a level's reach");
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
    RUN_CASE(test_node_errors_bound_the_drawn_surface());
    RUN_CASE(test_heightmap_sets_heights());
    RUN_CASE(test_queries_follow_the_triangles());
    RUN_CASE(test_holes_let_queries_through());
    RUN_CASE(test_box3d_cook_matches());
    RUN_CASE(test_bake_survives_its_file());
    RUN_CASE(test_paint_makes_the_control_map());
    RUN_CASE(test_selection_covers_the_terrain_once());
    RUN_CASE(test_patches_meet_on_cliffs());
    RUN_CASE(test_select_level_covers_the_terrain_once());
    RUN_CASE(test_selection_keeps_the_error_allowance());
    RUN_CASE(test_ridge_refines_only_around_it());
    RUN_CASE(test_view_allowance_and_shared_reaches());
    RUN_CASE(test_morph_share_matches_the_shader());
    RUN_CASE(test_sun_shadow_frame());
    RUN_CASE(test_sun_shadow_key());
    RUN_CASE(test_sun_shadow_needs_a_caster());
    RUN_CASE(test_sun_shadow_ridge());
    RUN_CASE(test_sun_shadow_sweep_matches_a_march());
    RUN_CASE(test_sun_shadow_wall_under_turned_suns());
    RUN_CASE(test_sun_shadow_reader());
    RUN_CASE(test_sun_shadow_shader_constants());
    RUN_CASE(test_modifiers_go_to_the_terrain_under_them());
    RUN_CASE(test_surface_material_follows_the_paint(ctx));
    RUN_CASE(test_colliders_hold_a_sphere(ctx));
    RUN_CASE(test_a_long_body_lies_on_fine_ground(ctx));
}

} // namespace

REGISTER_TEST_SUITE("terrain", run_terrain_suite)
