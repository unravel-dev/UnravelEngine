#include "terrain_renderer.h"

#include <engine/assets/asset_manager.h>
#include <engine/engine.h>
#include <engine/rendering/camera.h>
#include <engine/rendering/material_graph/graph_material.h>
#include <engine/settings/settings.h>
#include <engine/terrain/ecs/systems/terrain_system.h>

#include <graphics/device_caps.h>
#include <graphics/graphics.h>
#include <logging/logging.h>

#define XXH_INLINE_ALL
#include <filesystem/xxhash.h>

#include <algorithm>
#include <cmath>

namespace unravel
{

namespace
{
/// Bytes of one instance: four vec4 (vs_terrain.eshader's i_data0..3).
constexpr uint16_t TERRAIN_INSTANCE_STRIDE = 64;
/// Render frames reach fields are kept without a selection taking them, and the most kept at once.
constexpr uint32_t REACH_FIELDS_IDLE_FRAMES = 120;
constexpr size_t MAX_REACH_ENTRIES = 8;
/// Steps per doubling an allowance is taken in for its reach fields: about 4% apart.
constexpr float ALLOWANCE_STEPS_PER_DOUBLING = 16.0f;
/// The most layers one height page holds: a texture array of more is slow to create on some drivers, and WebGL 2
/// guarantees 256.
constexpr uint32_t MAX_PAGE_LAYERS = 256;

/// The stages of the Terrain Layers textures (mg_terrain.sh).
constexpr uint8_t TERRAIN_CONTROL_STAGE = 13;
constexpr uint8_t TERRAIN_ALBEDO_STAGE = 14;
constexpr uint8_t TERRAIN_NORMAL_STAGE = 15;
/// The stage of the heights a mesh blending into a terrain reads (mg_terrain.sh, MATERIAL_TERRAIN_BLEND).
constexpr uint8_t TERRAIN_BLEND_HEIGHTS_STAGE = 12;

/// A one-texel, one-layer array of @p format holding @p bytes: what bind_blend binds without a terrain.
auto make_stand_in_array(bgfx::TextureFormat::Enum format, const std::vector<uint8_t>& bytes) -> gfx::texture::ptr
{
    gfx::texture_desc desc;
    desc.size = {1, 1};
    desc.format = format;
    desc.flags = BGFX_SAMPLER_POINT | BGFX_SAMPLER_UVW_CLAMP;
    desc.layers = 1;
    auto texture = std::make_shared<gfx::texture>(desc);
    if(texture->is_valid())
    {
        bgfx::updateTexture2D(texture->native_handle(), 0, 0, 0, 0, 1, 1, bgfx::copy(bytes.data(), uint32_t(bytes.size())));
    }
    return texture;
}

/// The vertex of a patch grid: its x and z in grid points.
auto get_patch_layout() -> const bgfx::VertexLayout&
{
    static const bgfx::VertexLayout layout = []
    {
        bgfx::VertexLayout result;
        result.begin().add(bgfx::Attrib::Position, 2, bgfx::AttribType::Float).end();
        return result;
    }();
    return layout;
}

/// The base-2 logarithm of a power of two.
auto log2_of(uint32_t value) -> uint32_t
{
    uint32_t log = 0;
    while(value > 1)
    {
        value >>= 1;
        ++log;
    }
    return log;
}

/// @p settings' patch quads as a power of two from 16 to 64 that fits a tile of @p tile_quads.
auto get_patch_quads(const terrain_draw_settings& settings, uint32_t tile_quads) -> uint32_t
{
    uint32_t patch = terrain_layout::MIN_PATCH_QUADS;
    while(patch < 64 && patch * 2 <= settings.patch_quads)
    {
        patch *= 2;
    }
    return std::min(patch, tile_quads);
}

/// The levels a view draws a terrain at: its patches' quads, the coarsest level (a whole tile in one patch) and the
/// layout's node level of a level-0 patch.
struct terrain_levels
{
    uint32_t patch_quads = 32;
    uint32_t top_level = 0;
    uint32_t node_level_base = 0;
};

auto get_levels(const terrain_draw& draw) -> terrain_levels
{
    const terrain_layout& layout = draw.data->layout;
    terrain_levels levels;
    levels.patch_quads = get_patch_quads(draw.settings, layout.tile_quads);
    levels.top_level = log2_of(layout.tile_quads / levels.patch_quads);
    levels.node_level_base = log2_of(levels.patch_quads / terrain_layout::MIN_PATCH_QUADS);
    return levels;
}

/// The reach of level @p level at terrain point (@p x, @p z), in level-0 quads from the terrain's first sample:
/// bilinear between the corners of the level-(level+1) node it lies in (terrain_reach_fields).
/// Whether level @p level of @p draw morphs into a coarser one: a selection by reach fields, below its coarsest level.
auto has_morph_reach(const terrain_draw& draw, const terrain_levels& levels, uint32_t level) -> bool
{
    return draw.morphs && draw.reach_fields && level < levels.top_level && level < draw.reach_fields->reach.size();
}

auto read_reach(const terrain_draw& draw, const terrain_levels& levels, uint32_t level, float x, float z) -> float
{
    if(!has_morph_reach(draw, levels, level))
    {
        return TERRAIN_NEVER_MORPHS;
    }
    const math::uvec2 corners = draw.reach_fields->corners[level];
    const auto& reach = draw.reach_fields->reach[level];
    const float cell = float(levels.patch_quads << (level + 1));
    const float gx = std::clamp(x / cell, 0.0f, float(corners.x - 1));
    const float gz = std::clamp(z / cell, 0.0f, float(corners.y - 1));
    const uint32_t cx = std::min(uint32_t(gx), corners.x - 2);
    const uint32_t cz = std::min(uint32_t(gz), corners.y - 2);
    const float fx = gx - float(cx);
    const float fz = gz - float(cz);
    const auto at = [&](uint32_t ix, uint32_t iz)
    {
        return reach[size_t(iz) * corners.x + ix];
    };
    return math::mix(math::mix(at(cx, cz), at(cx + 1, cz), fx), math::mix(at(cx, cz + 1), at(cx + 1, cz + 1), fx), fz);
}

/// The most reach of level @p level over the square of @p quads level-0 quads from terrain quad (@p x, @p z): at one of
/// its corners, the field being bilinear over each level-(level+1) node and the square within one.
auto get_max_reach(const terrain_draw& draw, const terrain_levels& levels, uint32_t level, uint32_t x, uint32_t z, uint32_t quads)
    -> float
{
    const float x0 = float(x);
    const float z0 = float(z);
    const float x1 = float(x + quads);
    const float z1 = float(z + quads);
    return std::max({read_reach(draw, levels, level, x0, z0),
                     read_reach(draw, levels, level, x1, z0),
                     read_reach(draw, levels, level, x0, z1),
                     read_reach(draw, levels, level, x1, z1)});
}

/// @p value down to a step of ALLOWANCE_STEPS_PER_DOUBLING steps a doubling, never above it: views whose allowances
/// differ by less share their reach fields; 0 stays 0.
auto floor_to_allowance_step(float value) -> float
{
    return value > 0.0f ? std::exp2(std::floor(std::log2(value) * ALLOWANCE_STEPS_PER_DOUBLING) / ALLOWANCE_STEPS_PER_DOUBLING) : 0.0f;
}

/// Share of an orthographic view's allowance the ground at the farthest it shows may add (terrain_error_allowance).
constexpr float ORTHOGRAPHIC_EXTENT_SHARE = 0.5f;
/// The sine of the least pitch down an orthographic view's ground is measured along: lower looks along its far clip.
constexpr float MIN_ORTHOGRAPHIC_PITCH_SINE = 1.0e-3f;

/// How far an orthographic view of @p allowance shows ground from @p draw's LOD camera: along the view to the ground
/// under its middle (the camera's height above the ground over the sine of its pitch down, at most its far clip), and
/// its half diagonal across.
auto get_orthographic_reach(const terrain_draw& draw, const terrain_error_allowance& allowance) -> float
{
    const float along = allowance.view_depth_per_height > 0.0f
                            ? std::min(draw.lod_camera.y * allowance.view_depth_per_height, allowance.view_far)
                            : allowance.view_far;
    return std::sqrt(along * along + allowance.view_extent * allowance.view_extent);
}

/**
 * @brief The allowance @p draw's selection takes for @p view_allowance: an orthographic view's grows past the ground it
 * shows, by ORTHOGRAPHIC_EXTENT_SHARE of its own at the farthest LOD distance it shows (get_orthographic_reach), so its
 * pixels stay within a little more than the allowance and ground beyond the view, which its shadows draw, coarsens.
 */
auto get_selection_allowance(const terrain_draw& draw, const terrain_error_allowance& view_allowance) -> terrain_error_allowance
{
    if(view_allowance.view_extent <= 0.0f)
    {
        return view_allowance;
    }
    terrain_error_allowance allowance;
    allowance.constant = view_allowance.constant;
    allowance.per_distance =
        ORTHOGRAPHIC_EXTENT_SHARE * view_allowance.constant / std::max(get_orthographic_reach(draw, view_allowance), 1.0e-3f);
    return allowance;
}

/// The LOD distance past which @p allowance takes @p error: none where its constant part does, never where it does not
/// and nothing grows with distance.
auto get_error_reach(float error, const terrain_error_allowance& allowance) -> float
{
    const float beyond = error - allowance.constant;
    if(beyond <= 0.0f)
    {
        return 0.0f;
    }
    return allowance.per_distance > 0.0f ? beyond / allowance.per_distance : TERRAIN_NEVER_MORPHS;
}

/// The most reach of level @p finer_level of @p fields over level-(finer_level+2) node (@p nx, @p nz) and one
/// level-(finer_level+1) node around it: on the finer level's grid, which has twice the corners along each side.
auto get_finer_reach_near(const terrain_reach_fields& fields, uint32_t finer_level, uint32_t nx, uint32_t nz) -> float
{
    const math::uvec2 corners = fields.corners[finer_level];
    const auto& reach = fields.reach[finer_level];
    const uint32_t x0 = nx * 2 > 0 ? nx * 2 - 1 : 0;
    const uint32_t z0 = nz * 2 > 0 ? nz * 2 - 1 : 0;
    const uint32_t x1 = std::min(nx * 2 + 3, corners.x - 1);
    const uint32_t z1 = std::min(nz * 2 + 3, corners.y - 1);
    float nearby = 0.0f;
    for(uint32_t cz = z0; cz <= z1; ++cz)
    {
        for(uint32_t cx = x0; cx <= x1; ++cx)
        {
            nearby = std::max(nearby, reach[size_t(cz) * corners.x + cx]);
        }
    }
    return nearby;
}

/**
 * @brief The reach fields (terrain_reach_fields) of @p draw's data, patch quads and Detail Distance for a view that
 * allows @p allowance.
 *
 * Level L's reach over each level-(L+1) node N is at least:
 * - the distance at which N's ground drawn at level L+1 (its baked error) lies within the allowance;
 * - for level 0, the draw's Detail Distance;
 * - past level 0, (the most reach of level L-1 near N + a level-(L-1) node's diagonal) / (1 - TERRAIN_MORPH_SHARE).
 *   A level-(L-1) patch is drawn only nearer than its level's reach, so its vertices lie within that reach plus its
 *   diagonal: a level-L neighbour has not begun to morph there, and a finer patch meets a coarser one only fully
 *   morphed into it, never one two levels coarser.
 * A corner takes the most of the nodes around it, so the bilinear reach holds each bound all over each node.
 */
auto make_reach_fields(const terrain_draw& draw, const terrain_levels& levels, const terrain_error_allowance& allowance)
    -> std::shared_ptr<terrain_reach_fields>
{
    const terrain_layout& layout = draw.data->layout;
    auto made = std::make_shared<terrain_reach_fields>();
    auto& fields = *made;
    fields.corners.resize(levels.top_level);
    fields.reach.resize(levels.top_level);
    const uint32_t quads_x = layout.tiles_x * layout.tile_quads;
    const uint32_t quads_z = layout.tiles_z * layout.tile_quads;
    for(uint32_t level = 0; level < levels.top_level; ++level)
    {
        const uint32_t node_quads = levels.patch_quads << (level + 1);
        const uint32_t nodes_x = quads_x / node_quads;
        const uint32_t nodes_z = quads_z / node_quads;
        const uint32_t per_tile = layout.tile_quads / node_quads;
        const uint32_t node_level = levels.node_level_base + level + 1;
        const uint32_t node_offset = layout.get_node_level_offset(node_level);
        const math::uvec2 corners(nodes_x + 1, nodes_z + 1);
        fields.corners[level] = corners;
        auto& reach = fields.reach[level];
        reach.assign(size_t(corners.x) * corners.y, 0.0f);
        const float diagonal = level > 0 ? std::sqrt(2.0f) * float(levels.patch_quads << (level - 1)) * layout.sample_spacing : 0.0f;
        for(uint32_t nz = 0; nz < nodes_z; ++nz)
        {
            for(uint32_t nx = 0; nx < nodes_x; ++nx)
            {
                const uint32_t tile = (nz / per_tile) * layout.tiles_x + nx / per_tile;
                const uint32_t node = node_offset + (nz % per_tile) * per_tile + nx % per_tile;
                float need = get_error_reach(draw.data->tiles[tile].get_node_error(layout, node, level + 1), allowance);
                if(level == 0)
                {
                    need = std::max(need, draw.settings.detail_distance);
                }
                else
                {
                    need = std::max(need, (get_finer_reach_near(fields, level - 1, nx, nz) + diagonal) / (1.0f - TERRAIN_MORPH_SHARE));
                }
                for(uint32_t corner = 0; corner < 4; ++corner)
                {
                    float& value = reach[size_t(nz + (corner >> 1u)) * corners.x + nx + (corner & 1u)];
                    value = std::max(value, need);
                }
            }
        }
    }
    return made;
}

/// The LOD distance of the footprint of @p box (its x and z) from @p lod_camera (terrain_draw::lod_camera): the
/// least of its points'.
auto get_box_lod_distance(const math::vec3& lod_camera, const math::bbox& box) -> float
{
    const float dx = std::max({box.min.x - lod_camera.x, 0.0f, lod_camera.x - box.max.x});
    const float dz = std::max({box.min.z - lod_camera.z, 0.0f, lod_camera.z - box.max.z});
    return std::sqrt(dx * dx + dz * dz + lod_camera.y * lod_camera.y);
}

/// The world box of quads [first_x, first_x + quads) x [first_z, first_z + quads) of @p tile, between the heights of
/// the node bounds entry @p node.
auto make_node_box(const terrain_draw& draw, uint32_t tile, uint32_t first_x, uint32_t first_z, uint32_t quads, size_t node)
    -> math::bbox
{
    const terrain_data& data = *draw.data;
    const terrain_layout& layout = data.layout;
    const uint32_t tile_x = tile % layout.tiles_x;
    const uint32_t tile_z = tile / layout.tiles_x;
    const float spacing = layout.sample_spacing;
    const float x0 = draw.origin.x + float(tile_x * layout.tile_quads + first_x) * spacing;
    const float z0 = draw.origin.z + float(tile_z * layout.tile_quads + first_z) * spacing;
    const float size = float(quads) * spacing;
    const auto& bounds = data.tiles[tile].node_bounds;
    const float low = draw.origin.y + layout.decode_height(bounds[node * 2]);
    const float high = draw.origin.y + layout.decode_height(bounds[node * 2 + 1]);
    return math::bbox(x0, low, z0, x0 + size, high, z0 + size);
}

/**
 * @brief The highest ground of a terrain over a square of the world (x and z), read from the min/max tree: a node
 * inside the square, or one no wider than the finest size asked for, gives its highest point, so ground a little
 * beyond the square can count too.
 */
struct highest_ground_search
{
    const terrain_draw& draw;
    math::vec2 low{0.0f};
    math::vec2 high{0.0f};
    float finest = 0.0f;
    float best = 0.0f;

    void visit(uint32_t tile, uint32_t level, uint32_t node_x, uint32_t node_z)
    {
        const terrain_layout& layout = draw.data->layout;
        const uint32_t quads = terrain_layout::MIN_PATCH_QUADS << level;
        const size_t node = layout.get_node_level_offset(level) + size_t(node_z) * layout.get_nodes_per_edge(level) + node_x;
        const math::bbox box = make_node_box(draw, tile, node_x * quads, node_z * quads, quads, node);
        const bool overlaps = box.max.x >= low.x && box.min.x <= high.x && box.max.z >= low.y && box.min.z <= high.y;
        if(!overlaps || box.max.y <= best)
        {
            return;
        }
        const bool is_inside = box.min.x >= low.x && box.max.x <= high.x && box.min.z >= low.y && box.max.z <= high.y;
        if(is_inside || level == 0 || box.max.x - box.min.x <= finest)
        {
            best = box.max.y;
            return;
        }
        for(uint32_t child = 0; child < 4; ++child)
        {
            visit(tile, level - 1, node_x * 2 + (child & 1u), node_z * 2 + (child >> 1u));
        }
    }
};

/// How far around the camera, in multiples of its height above the ground under it, the ground it is measured above
/// is looked for (make_lod_camera).
constexpr float LOD_GROUND_REACH = 2.0f;

/**
 * @brief Where @p draw's LOD distances are measured from for a camera at @p camera_position: its x and z, and in y
 * its height above the highest ground near it, never less than 0.
 *
 * Near reaches LOD_GROUND_REACH times the camera's height above the ground under it (or under the terrain's nearest
 * point): ground within the reach is measured no farther than it is, so a slope rising to a high camera keeps its
 * detail, and ground beyond it at most sqrt(1 + 1 / LOD_GROUND_REACH^2) times as far (12% for a reach of 2).
 */
auto make_lod_camera(const terrain_draw& draw, const math::vec3& camera_position) -> math::vec3
{
    const terrain_layout& layout = draw.data->layout;
    const math::vec2 size = layout.get_size();
    const math::vec2 local(std::clamp(camera_position.x - draw.origin.x, 0.0f, size.x),
                           std::clamp(camera_position.z - draw.origin.z, 0.0f, size.y));
    const float ground = draw.origin.y + draw.data->sample_height(local).value_or(0.0f);
    const float reach = LOD_GROUND_REACH * std::max(camera_position.y - ground, 0.0f);
    highest_ground_search search{draw};
    search.low = math::vec2(camera_position.x - reach, camera_position.z - reach);
    search.high = math::vec2(camera_position.x + reach, camera_position.z + reach);
    search.finest = reach * 0.25f;
    search.best = ground;
    if(reach > 0.0f)
    {
        for(uint32_t tile = 0; tile < layout.get_tile_count(); ++tile)
        {
            search.visit(tile, layout.get_node_level_count() - 1, 0, 0);
        }
    }
    return {camera_position.x, std::max(camera_position.y - search.best, 0.0f), camera_position.z};
}

/// Where the quadtree selection of one tile stands: what a node's selection answers its parent.
enum class node_selection
{
    culled,
    out_of_range,
    selected,
};

/// The quadtree selection of one view (Strugar's CDLOD, its ranges the draw's reach fields): a node in reach of its
/// level and not of the next finer one is drawn whole; one that has children in their reach hands them down and draws
/// the quarters whose children are out of it.
struct terrain_selector
{
    terrain_draw& draw;
    const terrain_levels& levels;
    const math::frustum* frustum;
    const terrain_gpu_data* gpu;

    auto has_holes(uint32_t tile, uint32_t first_x, uint32_t first_z, uint32_t quads) const -> bool
    {
        if(gpu == nullptr)
        {
            // Before the first draw made the blocks: every patch of a tile with holes draws through its hole list,
            // which leaves out exactly its holes.
            return draw.data->tiles[tile].has_holes();
        }
        if(gpu->hole_blocks.empty() || gpu->hole_blocks[tile].empty())
        {
            return false;
        }
        const auto& blocks = gpu->hole_blocks[tile];
        const uint32_t block = terrain_layout::MIN_PATCH_QUADS;
        const uint32_t per_edge = draw.data->layout.tile_quads / block;
        const uint32_t bx0 = first_x / block;
        const uint32_t bz0 = first_z / block;
        const uint32_t bx1 = std::min((first_x + quads + block - 1) / block, per_edge);
        const uint32_t bz1 = std::min((first_z + quads + block - 1) / block, per_edge);
        for(uint32_t bz = bz0; bz < bz1; ++bz)
        {
            for(uint32_t bx = bx0; bx < bx1; ++bx)
            {
                if(blocks[bz * per_edge + bx] != 0)
                {
                    return true;
                }
            }
        }
        return false;
    }

    void add(uint32_t tile, uint32_t level, uint32_t first_x, uint32_t first_z, uint32_t grid_quads)
    {
        terrain_patch patch;
        patch.tile = tile;
        patch.level = level;
        patch.first_x = first_x;
        patch.first_z = first_z;
        patch.grid_quads = grid_quads;
        const uint32_t quads = grid_quads << level;
        patch.has_holes = has_holes(tile, first_x, first_z, quads);
        const terrain_layout& layout = draw.data->layout;
        const float x0 = float((tile % layout.tiles_x) * layout.tile_quads + first_x);
        const float z0 = float((tile / layout.tiles_x) * layout.tile_quads + first_z);
        const float x1 = x0 + float(quads);
        const float z1 = z0 + float(quads);
        patch.reach = math::vec4(read_reach(draw, levels, level, x0, z0),
                                 read_reach(draw, levels, level, x1, z0),
                                 read_reach(draw, levels, level, x0, z1),
                                 read_reach(draw, levels, level, x1, z1));
        draw.patches.push_back(patch);
    }

    /// The most reach of level @p level over the node of @p tile from its quad (@p first_x, @p first_z), @p quads wide.
    auto get_node_reach(uint32_t level, uint32_t tile, uint32_t first_x, uint32_t first_z, uint32_t quads) const -> float
    {
        const terrain_layout& layout = draw.data->layout;
        return get_max_reach(draw,
                             levels,
                             level,
                             (tile % layout.tiles_x) * layout.tile_quads + first_x,
                             (tile / layout.tiles_x) * layout.tile_quads + first_z,
                             quads);
    }

    auto select(uint32_t tile, uint32_t level, uint32_t node_x, uint32_t node_z) -> node_selection
    {
        const terrain_layout& layout = draw.data->layout;
        const uint32_t node_quads = levels.patch_quads << level;
        const uint32_t first_x = node_x * node_quads;
        const uint32_t first_z = node_z * node_quads;
        const uint32_t node_level = levels.node_level_base + level;
        const size_t node = layout.get_node_level_offset(node_level) + size_t(node_z) * layout.get_nodes_per_edge(node_level) + node_x;
        const math::bbox box = make_node_box(draw, tile, first_x, first_z, node_quads, node);
        if(frustum != nullptr && !frustum->test_aabb(box))
        {
            return node_selection::culled;
        }
        const float distance = get_box_lod_distance(draw.lod_camera, box);
        if(level < levels.top_level && distance > get_node_reach(level, tile, first_x, first_z, node_quads))
        {
            return node_selection::out_of_range;
        }
        if(level == 0 || distance > get_node_reach(level - 1, tile, first_x, first_z, node_quads))
        {
            add(tile, level, first_x, first_z, levels.patch_quads);
            return node_selection::selected;
        }
        const uint32_t half = levels.patch_quads / 2;
        for(uint32_t child = 0; child < 4; ++child)
        {
            const uint32_t cx = node_x * 2 + (child & 1u);
            const uint32_t cz = node_z * 2 + (child >> 1u);
            if(select(tile, level - 1, cx, cz) == node_selection::out_of_range)
            {
                // The child is too far for its own level: this node's quarter over it draws at this level.
                const uint32_t quarter_x = first_x + (((child & 1u) * half) << level);
                const uint32_t quarter_z = first_z + (((child >> 1u) * half) << level);
                add(tile, level, quarter_x, quarter_z, half);
            }
        }
        return node_selection::selected;
    }
};

/// Whether @p draw has patches to choose: baked tiles, and heights that fit in GPU memory (@p gpu, its GPU copy, when
/// it has one). A terrain whose heights did not fit draws nothing and casts no shadow.
auto can_select(const terrain_draw& draw, const terrain_gpu_data* gpu) -> bool
{
    return draw.data && !draw.data->tiles.empty() && (gpu == nullptr || !gpu->heights_failed);
}

/// The page of @p gpu holding the tile of @p draw under world point @p at, or under the terrain's nearest point.
auto get_page_at(const terrain_draw& draw, const terrain_gpu_data& gpu, const math::vec3& at) -> uint32_t
{
    const terrain_layout& layout = draw.data->layout;
    const float tile_size = layout.get_tile_size();
    const auto tile_along = [tile_size](float local, uint32_t tiles)
    {
        return uint32_t(std::clamp(std::floor(local / tile_size), 0.0f, float(tiles - 1)));
    };
    const uint32_t tile = tile_along(at.z - draw.origin.z, layout.tiles_z) * layout.tiles_x + tile_along(at.x - draw.origin.x, layout.tiles_x);
    return std::min(tile / gpu.tiles_per_page, uint32_t(gpu.pages.size() - 1));
}

/// Says once that a frame's instance buffers held no room for the terrain's patches.
void report_dropped_terrain_draw()
{
    static bool is_reported = false;
    if(!is_reported)
    {
        is_reported = true;
        APPLOG_WARNING("The terrain was left out of a frame. Its patches did not fit the frame's instance buffers.");
    }
}

/// The key of the hole index list of @p patch.
auto get_hole_key(const terrain_patch& patch) -> uint64_t
{
    const uint32_t values[5] = {patch.tile, patch.level, patch.first_x, patch.first_z, patch.grid_quads};
    return XXH3_64bits(values, sizeof(values));
}

/// The world position of @p patch's first sample, x and z.
auto get_patch_origin(const terrain_draw& draw, const terrain_patch& patch) -> math::vec2
{
    const terrain_layout& layout = draw.data->layout;
    const uint32_t tile_x = patch.tile % layout.tiles_x;
    const uint32_t tile_z = patch.tile / layout.tiles_x;
    return {draw.origin.x + float(tile_x * layout.tile_quads + patch.first_x) * layout.sample_spacing,
            draw.origin.z + float(tile_z * layout.tile_quads + patch.first_z) * layout.sample_spacing};
}

/// Writes @p patch's instance (vs_terrain.eshader's i_data0..3, terrain.sh) to @p out.
void write_patch_instance(const terrain_draw& draw, const terrain_gpu_data& gpu, const terrain_patch& patch, float* out)
{
    const terrain_layout& layout = draw.data->layout;
    const math::vec2 origin = get_patch_origin(draw, patch);
    const math::uvec2 level_origin = layout.get_atlas_level_origin(patch.level);
    out[0] = origin.x;
    out[1] = origin.y;
    out[2] = float(patch.grid_quads << patch.level) * layout.sample_spacing;
    out[3] = float(patch.tile % gpu.tiles_per_page);
    // Past the level's border of one sample.
    out[4] = float(level_origin.x + 1 + (patch.first_x >> patch.level));
    out[5] = float(level_origin.y + 1 + (patch.first_z >> patch.level));
    // The next coarser level, which the patch's vertices morph toward; the coarsest level does not morph and reads its
    // own.
    const uint32_t coarser = std::min(patch.level + 1, layout.get_atlas_level_count() - 1);
    const math::uvec2 coarser_origin = layout.get_atlas_level_origin(coarser);
    out[6] = float(coarser_origin.x + 1 + (patch.first_x >> coarser));
    out[7] = float(coarser_origin.y + 1 + (patch.first_z >> coarser));
    out[8] = float(patch.first_x) * layout.sample_spacing;
    out[9] = float(patch.first_z) * layout.sample_spacing;
    out[10] = 0.0f;
    out[11] = 0.0f;
    out[12] = patch.reach.x;
    out[13] = patch.reach.y;
    out[14] = patch.reach.z;
    out[15] = patch.reach.w;
}
} // namespace

terrain_renderer::terrain_renderer() = default;
terrain_renderer::~terrain_renderer() = default;

void terrain_renderer::set_wanted(bool is_wanted)
{
    if(is_wanted == is_wanted_)
    {
        return;
    }
    is_wanted_ = is_wanted;
    if(is_wanted && !vertex_shader_)
    {
        auto& am = engine::context().get_cached<asset_manager>();
        vertex_shader_ = am.get_asset<gfx::shader>("engine:/data/shaders/terrain/vs_terrain.eshader");
        fallback_fragment_ = am.get_asset<gfx::shader>("engine:/data/shaders/deferred_geom/fs_deferred_geom.eshader");
        shadow_fragment_ = am.get_asset<gfx::shader>("engine:/data/shaders/shadowmaps/packdepth/fs_shadowmaps_packdepth.eshader");
        // Uniforms before programs (the OpenGL order contract).
        create_uniforms();
        graph_programs_.init(vertex_shader_, material_domain::surface, false);
        fallback_program_ = std::make_unique<gpu_program>(vertex_shader_, gfx::shader::DEFAULT_VARIANT, fallback_fragment_);
        static const char* const pack_variants[2][2] = {{"default", "vsm"}, {"linear", "vsm_linear"}};
        for(int linear = 0; linear < 2; ++linear)
        {
            for(int vsm = 0; vsm < 2; ++vsm)
            {
                shadow_programs_[linear][vsm] = std::make_unique<gpu_program>(vertex_shader_,
                                                                              linear ? "shadow_linear" : "position",
                                                                              shadow_fragment_,
                                                                              pack_variants[linear][vsm]);
            }
        }
        return;
    }
    if(fallback_program_)
    {
        fallback_program_->set_wanted(is_wanted);
    }
    for(auto& row : shadow_programs_)
    {
        for(auto& program : row)
        {
            if(program)
            {
                program->set_wanted(is_wanted);
            }
        }
    }
    for(auto& entry : position_programs_)
    {
        entry.second->set_wanted(is_wanted);
    }
    for(auto* programs : {&far_canopy_programs_, &far_canopy_position_programs_})
    {
        for(auto& entry : *programs)
        {
            entry.second->set_wanted(is_wanted);
        }
    }
    if(!is_wanted)
    {
        graph_programs_.release_unused();
        patch_meshes_.clear();
        reach_entries_.clear();
    }
}

void terrain_renderer::create_uniforms()
{
    if(u_terrain_params_)
    {
        return;
    }
    uniforms_cache cache;
    cache.cache_uniform(nullptr, u_terrain_params_, "u_terrain_params", bgfx::UniformType::Vec4);
    cache.cache_uniform(nullptr, u_terrain_camera_, "u_terrain_camera", bgfx::UniformType::Vec4);
    cache.cache_uniform(nullptr, s_terrain_heights_, "s_terrain_heights", bgfx::UniformType::Sampler);
    cache.cache_uniform(nullptr, u_terrain_layout_, "u_terrain_layout", bgfx::UniformType::Vec4);
    cache.cache_uniform(nullptr, u_terrain_tiles_, "u_terrain_tiles", bgfx::UniformType::Vec4);
    cache.cache_uniform(nullptr, u_terrain_layer_params_, "u_terrain_layer_params", bgfx::UniformType::Vec4, uint16_t(MAX_TERRAIN_LAYERS * 2));
    cache.cache_uniform(nullptr, s_terrain_control_, "s_terrain_control", bgfx::UniformType::Sampler);
    cache.cache_uniform(nullptr, s_terrain_albedo_, "s_terrain_albedo", bgfx::UniformType::Sampler);
    cache.cache_uniform(nullptr, s_terrain_normal_, "s_terrain_normal", bgfx::UniformType::Sampler);
    cache.cache_uniform(nullptr, u_terrain_blend_, "u_terrain_blend", bgfx::UniformType::Vec4);
    cache.cache_uniform(nullptr, u_terrain_blend_tiles_, "u_terrain_blend_tiles", bgfx::UniformType::Vec4);
    cache.cache_uniform(nullptr, s_terrain_blend_heights_, "s_terrain_blend_heights", bgfx::UniformType::Sampler);
}

void terrain_renderer::set_layers(terrain_draw& draw, const std::vector<terrain_layer>& layers)
{
    draw.layer_params = make_terrain_layer_params(layers);
    auto arrays = engine::context().get_cached<terrain_system>().get_layer_arrays(layers);
    if(arrays->prepare())
    {
        draw.layers = std::move(arrays);
        return;
    }
    if(!stand_in_layers_)
    {
        stand_in_layers_ = std::make_shared<terrain_layer_arrays>(std::vector<terrain_layer>{});
    }
    stand_in_layers_->prepare();
    draw.layers = stand_in_layers_;
}

void terrain_renderer::select(terrain_draw& draw,
                              const math::vec3& camera_position,
                              const math::frustum* frustum,
                              const terrain_error_allowance& allowance) const
{
    draw.patches.clear();
    draw.reach_fields.reset();
    const auto* gpu = draw.data ? draw.data->get_gpu_data() : nullptr;
    if(!can_select(draw, gpu))
    {
        return;
    }
    const terrain_layout& layout = draw.data->layout;
    const terrain_levels levels = get_levels(draw);
    draw.morphs = true;
    draw.lod_camera = make_lod_camera(draw, camera_position);
    draw.reach_fields = get_reach_fields(draw, get_selection_allowance(draw, allowance));
    terrain_selector selector{draw, levels, frustum, gpu};
    for(uint32_t tile = 0; tile < layout.get_tile_count(); ++tile)
    {
        selector.select(tile, levels.top_level, 0, 0);
    }
}

auto terrain_renderer::get_reach_fields(const terrain_draw& draw, const terrain_error_allowance& allowance) const
    -> std::shared_ptr<const terrain_reach_fields>
{
    const uint32_t frame = gfx::get_render_frame();
    const uint32_t patch_quads = get_levels(draw).patch_quads;
    const terrain_error_allowance stepped{floor_to_allowance_step(allowance.per_distance), floor_to_allowance_step(allowance.constant)};
    // Fields of data let go, or that no selection took for a while, go.
    const auto is_idle = [frame](const reach_entry& entry)
    {
        return entry.data.expired() || frame - entry.used_frame > REACH_FIELDS_IDLE_FRAMES;
    };
    reach_entries_.erase(std::remove_if(reach_entries_.begin(), reach_entries_.end(), is_idle), reach_entries_.end());
    // The fields of the draw's data with its patches and Detail Distance under the stepped allowance.
    const auto is_for_draw = [&](const reach_entry& entry)
    {
        return entry.data.lock() == draw.data && entry.patch_quads == patch_quads &&
               entry.detail_distance == draw.settings.detail_distance && entry.allowance == stepped;
    };
    for(auto& entry : reach_entries_)
    {
        if(is_for_draw(entry))
        {
            entry.used_frame = frame;
            return entry.fields;
        }
    }
    // Past the most kept, the one taken longest ago makes room, unless every one was taken this frame: views of many
    // terrains keep them all.
    if(reach_entries_.size() >= MAX_REACH_ENTRIES)
    {
        const auto oldest = std::min_element(reach_entries_.begin(),
                                             reach_entries_.end(),
                                             [](const reach_entry& a, const reach_entry& b)
                                             {
                                                 return a.used_frame < b.used_frame;
                                             });
        if(oldest->used_frame != frame)
        {
            reach_entries_.erase(oldest);
        }
    }
    reach_entry entry;
    entry.data = draw.data;
    entry.patch_quads = patch_quads;
    entry.detail_distance = draw.settings.detail_distance;
    entry.allowance = stepped;
    entry.fields = make_reach_fields(draw, get_levels(draw), stepped);
    entry.used_frame = frame;
    reach_entries_.push_back(entry);
    return entry.fields;
}

auto terrain_renderer::get_view_error_allowance(const camera& view, float pixel_error) -> terrain_error_allowance
{
    const float height = float(std::max(view.get_viewport_size().height, 1u));
    terrain_error_allowance allowance;
    if(view.get_projection_mode() == projection_mode::orthographic)
    {
        const float half_height = view.get_ortho_size();
        const float aspect = view.get_aspect_ratio();
        const float down = -view.z_unit_axis().y;
        allowance.constant = pixel_error * 2.0f * half_height / height;
        allowance.view_extent = half_height * std::sqrt(1.0f + aspect * aspect);
        allowance.view_depth_per_height = down > MIN_ORTHOGRAPHIC_PITCH_SINE ? 1.0f / down : 0.0f;
        allowance.view_far = view.get_far_clip();
        return allowance;
    }
    allowance.per_distance = pixel_error * 2.0f * std::tan(math::radians(view.get_fov()) * 0.5f) / height;
    return allowance;
}

auto terrain_renderer::get_project_error_allowance(const camera& view) -> terrain_error_allowance
{
    const auto& ctx = engine::context();
    const auto terrain = ctx.has<settings>() ? ctx.get<settings>().graphics.terrain : settings::graphics_settings::terrain_settings{};
    return get_view_error_allowance(view, terrain.get_pixel_error());
}

void terrain_renderer::select_level(terrain_draw& draw, uint32_t level) const
{
    draw.patches.clear();
    draw.morphs = false;
    draw.lod_camera = math::vec3(0.0f);
    draw.reach_fields.reset();
    const auto* gpu = draw.data ? draw.data->get_gpu_data() : nullptr;
    if(!can_select(draw, gpu))
    {
        return;
    }
    const terrain_layout& layout = draw.data->layout;
    const terrain_levels levels = get_levels(draw);
    const uint32_t chosen = std::min(level, levels.top_level);
    const uint32_t node_quads = levels.patch_quads << chosen;
    const uint32_t per_edge = layout.tile_quads / node_quads;
    terrain_selector selector{draw, levels, nullptr, gpu};
    draw.patches.reserve(size_t(layout.get_tile_count()) * per_edge * per_edge);
    for(uint32_t tile = 0; tile < layout.get_tile_count(); ++tile)
    {
        for(uint32_t node_z = 0; node_z < per_edge; ++node_z)
        {
            for(uint32_t node_x = 0; node_x < per_edge; ++node_x)
            {
                selector.add(tile, chosen, node_x * node_quads, node_z * node_quads, levels.patch_quads);
            }
        }
    }
}

auto terrain_renderer::get_lod_distance(const terrain_draw& draw, const math::vec2& world_xz) -> float
{
    const math::vec3 offset(world_xz.x - draw.lod_camera.x, draw.lod_camera.y, world_xz.y - draw.lod_camera.z);
    return math::length(offset);
}

auto terrain_renderer::get_morph_reach(const terrain_draw& draw, uint32_t level, const math::vec2& world_xz) -> float
{
    if(!draw.data)
    {
        return TERRAIN_NEVER_MORPHS;
    }
    const float spacing = draw.data->layout.sample_spacing;
    return read_reach(draw, get_levels(draw), level, (world_xz.x - draw.origin.x) / spacing, (world_xz.y - draw.origin.z) / spacing);
}

auto terrain_renderer::get_patch_bounds(const terrain_draw& draw, const terrain_patch& patch) -> math::bbox
{
    const terrain_layout& layout = draw.data->layout;
    const uint32_t quads = patch.grid_quads << patch.level;
    // The smallest node of the tree that holds the patch: a quarter lies in its parent's child node.
    const uint32_t node_level = log2_of(quads / terrain_layout::MIN_PATCH_QUADS);
    const uint32_t per_edge = layout.get_nodes_per_edge(node_level);
    const size_t node = layout.get_node_level_offset(node_level) + size_t(patch.first_z / quads) * per_edge + patch.first_x / quads;
    return make_node_box(draw, patch.tile, patch.first_x, patch.first_z, quads, node);
}

auto terrain_renderer::has_instance_room(uint32_t patches) -> bool
{
    return patches == 0 || bgfx::getAvailInstanceDataBuffer(patches, TERRAIN_INSTANCE_STRIDE) >= patches;
}

auto terrain_renderer::get_gpu_data(const terrain_data& data) -> terrain_gpu_data*
{
    if(auto* existing = data.get_gpu_data())
    {
        return existing->heights_failed ? nullptr : existing;
    }
    const terrain_layout& layout = data.layout;
    const auto& caps = gfx::get_device_caps();
    auto gpu = std::make_unique<terrain_gpu_data>();
    gpu->tiles_per_page = std::clamp(caps.max_texture_layers, 1u, MAX_PAGE_LAYERS);
    const uint32_t width = layout.get_atlas_width();
    const uint32_t height = layout.get_atlas_height();
    const uint32_t tile_count = layout.get_tile_count();
    for(uint32_t first = 0; first < tile_count; first += gpu->tiles_per_page)
    {
        terrain_gpu_data::page page;
        page.first_tile = first;
        page.tile_count = std::min(gpu->tiles_per_page, tile_count - first);
        gfx::texture_desc desc;
        desc.size = {width, height};
        desc.format = bgfx::TextureFormat::RG8;
        desc.flags = BGFX_SAMPLER_POINT | BGFX_SAMPLER_UVW_CLAMP;
        desc.layers = uint16_t(page.tile_count);
        // Made without contents and filled layer by layer: the terrain_data keeps the heights, so no second copy
        // stays on the CPU for a restore.
        page.heights = std::make_shared<gfx::texture>(desc);
        if(!page.heights->is_valid())
        {
            APPLOG_ERROR("The terrain's heights did not fit in GPU memory, so it is not drawn.");
            auto failed = std::make_unique<terrain_gpu_data>();
            failed->heights_failed = true;
            data.set_gpu_data(std::move(failed));
            return nullptr;
        }
        for(uint32_t layer = 0; layer < page.tile_count; ++layer)
        {
            const auto& atlas = data.tiles[first + layer].atlas;
            const bgfx::Memory* mem = bgfx::alloc(uint32_t(atlas.size() * 2));
            for(size_t i = 0; i < atlas.size(); ++i)
            {
                mem->data[i * 2] = uint8_t(atlas[i] >> 8);
                mem->data[i * 2 + 1] = uint8_t(atlas[i] & 0xffu);
            }
            bgfx::updateTexture2D(page.heights->native_handle(), uint16_t(layer), 0, 0, 0, uint16_t(width), uint16_t(height), mem);
        }
        gpu->pages.push_back(std::move(page));
    }
    if(data.has_holes())
    {
        const uint32_t block = terrain_layout::MIN_PATCH_QUADS;
        const uint32_t per_edge = layout.tile_quads / block;
        gpu->hole_blocks.resize(tile_count);
        for(uint32_t tile = 0; tile < tile_count; ++tile)
        {
            const terrain_tile& source = data.tiles[tile];
            if(!source.has_holes())
            {
                continue;
            }
            auto& blocks = gpu->hole_blocks[tile];
            blocks.assign(size_t(per_edge) * per_edge, 0);
            for(uint32_t z = 0; z < layout.tile_quads; ++z)
            {
                for(uint32_t x = 0; x < layout.tile_quads; ++x)
                {
                    if(source.is_hole(layout, x, z))
                    {
                        blocks[(z / block) * per_edge + x / block] = 1;
                    }
                }
            }
        }
    }
    data.set_gpu_data(std::move(gpu));
    return data.get_gpu_data();
}

auto terrain_renderer::make_control_pages(const terrain_data& data, terrain_gpu_data& gpu) -> bool
{
    if(gpu.has_control || gpu.control_failed)
    {
        return gpu.has_control;
    }
    // The control maps: a texel per level-0 sample, the first layer where nothing is painted. Made at the first draw
    // of a material that reads them, so a terrain drawn without Terrain Layers keeps none.
    const terrain_layout& layout = data.layout;
    const uint32_t samples = layout.tile_quads + 1;
    for(auto& page : gpu.pages)
    {
        gfx::texture_desc desc;
        desc.size = {samples, samples};
        desc.format = bgfx::TextureFormat::RGBA8;
        desc.flags = BGFX_SAMPLER_POINT | BGFX_SAMPLER_UVW_CLAMP;
        desc.layers = uint16_t(page.tile_count);
        page.control = std::make_shared<gfx::texture>(desc);
        if(!page.control->is_valid())
        {
            APPLOG_ERROR("The terrain's control maps did not fit in GPU memory.");
            gpu.control_failed = true;
            return false;
        }
        for(uint32_t layer = 0; layer < page.tile_count; ++layer)
        {
            const auto& control = data.tiles[page.first_tile + layer].control;
            const bgfx::Memory* mem = bgfx::alloc(samples * samples * 4u);
            for(size_t i = 0; i < size_t(samples) * samples; ++i)
            {
                const uint32_t value = control.empty() ? 0u : control[i];
                mem->data[i * 4] = uint8_t(value & 0xffu);
                mem->data[i * 4 + 1] = uint8_t((value >> 8u) & 0xffu);
                mem->data[i * 4 + 2] = uint8_t((value >> 16u) & 0xffu);
                mem->data[i * 4 + 3] = 0;
            }
            bgfx::updateTexture2D(page.control->native_handle(), uint16_t(layer), 0, 0, 0, uint16_t(samples), uint16_t(samples), mem);
        }
    }
    gpu.has_control = true;
    return true;
}

auto terrain_renderer::get_patch_mesh(uint32_t grid_quads) -> const patch_mesh&
{
    auto found = patch_meshes_.find(grid_quads);
    if(found != patch_meshes_.end())
    {
        return found->second;
    }
    const uint32_t row = grid_quads + 1;
    const bgfx::Memory* vertices = bgfx::alloc(row * row * sizeof(float) * 2);
    auto* positions = reinterpret_cast<float*>(vertices->data);
    for(uint32_t z = 0; z < row; ++z)
    {
        for(uint32_t x = 0; x < row; ++x)
        {
            positions[(z * row + x) * 2] = float(x);
            positions[(z * row + x) * 2 + 1] = float(z);
        }
    }
    // Each quad splits along its diagonal from (1, 0) to (0, 1), as the physics height fields do, and winds clockwise
    // seen from above: the engine's front faces.
    const bgfx::Memory* indices = bgfx::alloc(grid_quads * grid_quads * 6 * sizeof(uint16_t));
    auto* out = reinterpret_cast<uint16_t*>(indices->data);
    for(uint32_t z = 0; z < grid_quads; ++z)
    {
        for(uint32_t x = 0; x < grid_quads; ++x)
        {
            const uint16_t v00 = uint16_t(z * row + x);
            const uint16_t v10 = uint16_t(v00 + 1);
            const uint16_t v01 = uint16_t(v00 + row);
            const uint16_t v11 = uint16_t(v01 + 1);
            *out++ = v00;
            *out++ = v01;
            *out++ = v10;
            *out++ = v11;
            *out++ = v10;
            *out++ = v01;
        }
    }
    patch_mesh mesh;
    mesh.vertices = std::make_shared<gfx::vertex_buffer>(vertices, get_patch_layout());
    mesh.indices = std::make_shared<gfx::index_buffer>(indices);
    mesh.index_count = grid_quads * grid_quads * 6;
    return patch_meshes_.emplace(grid_quads, std::move(mesh)).first->second;
}

auto terrain_renderer::get_hole_indices(const terrain_draw& draw, terrain_gpu_data& gpu, const terrain_patch& patch)
    -> std::shared_ptr<gfx::index_buffer>
{
    const uint64_t key = get_hole_key(patch);
    auto found = gpu.hole_indices.find(key);
    if(found != gpu.hole_indices.end())
    {
        return found->second;
    }
    const terrain_layout& layout = draw.data->layout;
    const terrain_tile& tile = draw.data->tiles[patch.tile];
    const uint32_t row = patch.grid_quads + 1;
    const uint32_t step = 1u << patch.level;
    std::vector<uint16_t> indices;
    indices.reserve(size_t(patch.grid_quads) * patch.grid_quads * 6);
    for(uint32_t z = 0; z < patch.grid_quads; ++z)
    {
        for(uint32_t x = 0; x < patch.grid_quads; ++x)
        {
            // A quad of a coarse level is a hole only where every level-0 quad under it is: from afar the ground
            // stays closed rather than open past what a mesh over the hole covers.
            bool is_hole = true;
            for(uint32_t fz = 0; fz < step && is_hole; ++fz)
            {
                for(uint32_t fx = 0; fx < step && is_hole; ++fx)
                {
                    is_hole = tile.is_hole(layout, patch.first_x + x * step + fx, patch.first_z + z * step + fz);
                }
            }
            if(is_hole)
            {
                continue;
            }
            const uint16_t v00 = uint16_t(z * row + x);
            const uint16_t v10 = uint16_t(v00 + 1);
            const uint16_t v01 = uint16_t(v00 + row);
            const uint16_t v11 = uint16_t(v01 + 1);
            indices.insert(indices.end(), {v00, v01, v10, v11, v10, v01});
        }
    }
    std::shared_ptr<gfx::index_buffer> buffer;
    if(!indices.empty())
    {
        buffer = std::make_shared<gfx::index_buffer>(bgfx::copy(indices.data(), uint32_t(indices.size() * sizeof(uint16_t))));
    }
    gpu.hole_indices.emplace(key, buffer);
    return buffer;
}

void terrain_renderer::bind_terrain(const terrain_draw& draw, const terrain_gpu_data& gpu, uint32_t page, uint32_t grid_quads, bool with_layers)
{
    const terrain_layout& layout = draw.data->layout;
    const math::vec4 params(float(grid_quads), draw.origin.y + layout.height_min, layout.get_height_step(), 0.0f);
    gfx::set_uniform(u_terrain_params_, params);
    gfx::set_uniform(u_terrain_camera_, math::vec4(draw.lod_camera, 0.0f));
    gfx::set_texture(s_terrain_heights_, 7, gpu.pages[page].heights);
    if(with_layers)
    {
        bind_layers(draw, gpu, page);
    }
}

void terrain_renderer::bind_layers(const terrain_draw& draw, const terrain_gpu_data& gpu, uint32_t page)
{
    // mg_terrain.sh's Terrain Layers: the page's control maps and the layer arrays, on the stages a graph using it
    // leaves (MATERIAL_GRAPH_MAX_TERRAIN_TEXTURES).
    const terrain_layout& layout = draw.data->layout;
    const math::vec4 placement(draw.origin.x, draw.origin.z, layout.get_tile_size(), 1.0f / layout.sample_spacing);
    const math::vec4 tiles(float(layout.tiles_x),
                           float(layout.tile_quads),
                           float(gpu.pages[page].first_tile),
                           draw.layers->get_normal_channels());
    gfx::set_uniform(u_terrain_layout_, placement);
    gfx::set_uniform(u_terrain_tiles_, tiles);
    u_terrain_layer_params_->set_uniform(draw.layer_params.data(), uint16_t(draw.layer_params.size()));
    gfx::set_texture(s_terrain_control_, TERRAIN_CONTROL_STAGE, gpu.pages[page].control);
    gfx::set_texture(s_terrain_albedo_, TERRAIN_ALBEDO_STAGE, draw.layers->get_array(terrain_layer_arrays::kind::albedo));
    gfx::set_texture(s_terrain_normal_, TERRAIN_NORMAL_STAGE, draw.layers->get_array(terrain_layer_arrays::kind::normal));
}

void terrain_renderer::bind_blend(const terrain_draw* draw, const math::vec3& at)
{
    if(!u_terrain_blend_)
    {
        return;
    }
    auto* gpu = draw != nullptr && draw->data && draw->layers ? get_gpu_data(*draw->data) : nullptr;
    if(gpu != nullptr && !gpu->pages.empty() && make_control_pages(*draw->data, *gpu))
    {
        const terrain_layout& layout = draw->data->layout;
        const uint32_t page_index = get_page_at(*draw, *gpu, at);
        const auto& page = gpu->pages[page_index];
        bind_layers(*draw, *gpu, page_index);
        gfx::set_texture(s_terrain_blend_heights_, TERRAIN_BLEND_HEIGHTS_STAGE, page.heights);
        // Level 0's first sample, past the atlas border of one sample (write_patch_instance).
        const float first_sample = float(layout.get_atlas_level_origin(0).x + 1);
        gfx::set_uniform(u_terrain_blend_,
                         math::vec4(1.0f, draw->origin.y + layout.height_min, layout.get_height_step(), first_sample));
        gfx::set_uniform(u_terrain_blend_tiles_, math::vec4(float(layout.tiles_z), float(page.tile_count), 0.0f, 0.0f));
        return;
    }
    if(!stand_in_layers_)
    {
        stand_in_layers_ = std::make_shared<terrain_layer_arrays>(std::vector<terrain_layer>{});
    }
    if(!stand_in_heights_)
    {
        stand_in_heights_ = make_stand_in_array(bgfx::TextureFormat::RG8, {0, 0});
        stand_in_control_ = make_stand_in_array(bgfx::TextureFormat::RGBA8, {0, 0, 0, 0});
    }
    stand_in_layers_->prepare();
    const terrain_layer_params params = make_terrain_layer_params({});
    gfx::set_uniform(u_terrain_layout_, math::vec4(0.0f, 0.0f, 1.0f, 1.0f));
    gfx::set_uniform(u_terrain_tiles_, math::vec4(1.0f, 1.0f, 0.0f, stand_in_layers_->get_normal_channels()));
    u_terrain_layer_params_->set_uniform(params.data(), uint16_t(params.size()));
    gfx::set_texture(s_terrain_control_, TERRAIN_CONTROL_STAGE, stand_in_control_);
    gfx::set_texture(s_terrain_albedo_, TERRAIN_ALBEDO_STAGE, stand_in_layers_->get_array(terrain_layer_arrays::kind::albedo));
    gfx::set_texture(s_terrain_normal_, TERRAIN_NORMAL_STAGE, stand_in_layers_->get_array(terrain_layer_arrays::kind::normal));
    gfx::set_texture(s_terrain_blend_heights_, TERRAIN_BLEND_HEIGHTS_STAGE, stand_in_heights_);
    gfx::set_uniform(u_terrain_blend_, math::vec4(0.0f));
    gfx::set_uniform(u_terrain_blend_tiles_, math::vec4(1.0f, 1.0f, 0.0f, 0.0f));
}

auto terrain_renderer::bind_tile_layers(const terrain_draw& draw, uint32_t tile) -> bool
{
    if(!is_wanted_ || !draw.data || !draw.layers || tile >= draw.data->tiles.size())
    {
        return false;
    }
    auto* gpu = get_gpu_data(*draw.data);
    if(gpu == nullptr || !make_control_pages(*draw.data, *gpu))
    {
        return false;
    }
    const auto page = uint32_t(tile / gpu->tiles_per_page);
    if(page >= gpu->pages.size())
    {
        return false;
    }
    bind_layers(draw, *gpu, page);
    return true;
}

template<typename Include>
auto terrain_renderer::submit_patches(bgfx::ViewId view,
                                      const terrain_draw& draw,
                                      gfx::program::handle_type_t program,
                                      uint64_t state,
                                      uint32_t stencil,
                                      const std::function<void()>& set_values,
                                      bool with_layers,
                                      Include include,
                                      bool* is_complete) -> uint32_t
{
    auto* gpu = get_gpu_data(*draw.data);
    if(gpu == nullptr || draw.patches.empty())
    {
        return 0;
    }
    if(with_layers && !make_control_pages(*draw.data, *gpu))
    {
        with_layers = false;
    }
    const uint32_t patch_quads = get_levels(draw).patch_quads;
    const uint32_t grids[2] = {patch_quads, patch_quads / 2};
    uint32_t draws = 0;
    std::vector<const terrain_patch*> batch;
    for(uint32_t page = 0; page < uint32_t(gpu->pages.size()); ++page)
    {
        const auto& source = gpu->pages[page];
        const auto in_page = [&](const terrain_patch& patch)
        {
            return patch.tile >= source.first_tile && patch.tile < source.first_tile + source.tile_count && include(patch);
        };
        for(const uint32_t grid : grids)
        {
            batch.clear();
            for(const auto& patch : draw.patches)
            {
                if(patch.grid_quads == grid && !patch.has_holes && in_page(patch))
                {
                    batch.push_back(&patch);
                }
            }
            if(batch.empty())
            {
                continue;
            }
            const uint32_t count = uint32_t(batch.size());
            if(bgfx::getAvailInstanceDataBuffer(count, TERRAIN_INSTANCE_STRIDE) < count)
            {
                report_dropped_terrain_draw();
                if(is_complete != nullptr)
                {
                    *is_complete = false;
                }
                continue;
            }
            bgfx::InstanceDataBuffer instances;
            bgfx::allocInstanceDataBuffer(&instances, count, TERRAIN_INSTANCE_STRIDE);
            for(uint32_t i = 0; i < count; ++i)
            {
                write_patch_instance(draw, *gpu, *batch[i], reinterpret_cast<float*>(instances.data + i * TERRAIN_INSTANCE_STRIDE));
            }
            const auto& mesh = get_patch_mesh(grid);
            bind_terrain(draw, *gpu, page, grid, with_layers);
            set_values();
            bgfx::setVertexBuffer(0, mesh.vertices->native_handle());
            bgfx::setIndexBuffer(mesh.indices->native_handle());
            bgfx::setInstanceDataBuffer(&instances);
            if(state != 0)
            {
                bgfx::setState(state);
            }
            if(stencil != BGFX_STENCIL_NONE)
            {
                bgfx::setStencil(stencil);
            }
            bgfx::submit(view, program, 0, BGFX_DISCARD_ALL);
            ++draws;
        }
        // Patches with holes draw one by one, with the quads that are not holes.
        for(const auto& patch : draw.patches)
        {
            if(!patch.has_holes || !in_page(patch))
            {
                continue;
            }
            // A patch that is all holes has nothing to draw.
            const auto indices = get_hole_indices(draw, *gpu, patch);
            if(!indices)
            {
                continue;
            }
            if(bgfx::getAvailInstanceDataBuffer(1, TERRAIN_INSTANCE_STRIDE) < 1)
            {
                report_dropped_terrain_draw();
                if(is_complete != nullptr)
                {
                    *is_complete = false;
                }
                continue;
            }
            bgfx::InstanceDataBuffer instance;
            bgfx::allocInstanceDataBuffer(&instance, 1, TERRAIN_INSTANCE_STRIDE);
            write_patch_instance(draw, *gpu, patch, reinterpret_cast<float*>(instance.data));
            const auto& mesh = get_patch_mesh(patch.grid_quads);
            bind_terrain(draw, *gpu, page, patch.grid_quads, with_layers);
            set_values();
            bgfx::setVertexBuffer(0, mesh.vertices->native_handle());
            bgfx::setIndexBuffer(indices->native_handle());
            bgfx::setInstanceDataBuffer(&instance);
            if(state != 0)
            {
                bgfx::setState(state);
            }
            if(stencil != BGFX_STENCIL_NONE)
            {
                bgfx::setStencil(stencil);
            }
            bgfx::submit(view, program, 0, BGFX_DISCARD_ALL);
            ++draws;
        }
    }
    return draws;
}

auto terrain_renderer::submit_g_buffer(bgfx::ViewId view,
                                       const terrain_draw& draw,
                                       const graph_material* mat,
                                       uint32_t stencil,
                                       const std::function<void(const graph_material*)>& set_values) -> uint32_t
{
    if(!is_wanted_)
    {
        return 0;
    }
    gpu_program* program = nullptr;
    // A graph whose pixels read what only its own vertex shader writes cannot pair with the terrain's.
    const bool can_draw_graph = mat != nullptr && !mat->is_forward() && !mat->reads_vertex_outputs();
    if(can_draw_graph)
    {
        program = graph_programs_.begin(*mat, gfx::shader::DEFAULT_VARIANT, gfx::shader::DEFAULT_VARIANT);
    }
    const bool uses_graph = program != nullptr;
    if(!uses_graph)
    {
        if(!fallback_program_ || !fallback_program_->begin())
        {
            return 0;
        }
        program = fallback_program_.get();
    }
    // A graph's values and its render states are bound before each draw, a submit discards them; the default surface
    // draws one-sided and depth-tested as the engine's (reversed) depth wants.
    const uint64_t fallback_state =
        BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | BGFX_STATE_WRITE_Z | BGFX_STATE_MSAA | gfx::depth_test_nearer | BGFX_STATE_CULL_CCW;
    const auto set_draw_values = [&]()
    {
        set_values(uses_graph ? mat : nullptr);
    };
    const uint64_t patch_state = uses_graph ? 0 : fallback_state;
    // A graph with Terrain Layers reads the control maps and the layer arrays.
    const bool with_layers = uses_graph && mat->uses_terrain_layers() && draw.layers;
    const auto any = [](const terrain_patch&)
    {
        return true;
    };
    const uint32_t draws =
        submit_patches(view, draw, program->native_handle(), patch_state, stencil, set_draw_values, with_layers, any);
    program->end();
    return draws;
}

auto terrain_renderer::submit_shadow(bgfx::ViewId view,
                                     const terrain_draw& draw,
                                     uint32_t tile,
                                     const terrain_shadow_pack& pack,
                                     uint64_t state,
                                     uint32_t stencil) -> uint32_t
{
    if(!is_wanted_)
    {
        return 0;
    }
    auto& program = shadow_programs_[pack.linear ? 1 : 0][pack.vsm ? 1 : 0];
    if(!program || !program->begin())
    {
        return 0;
    }
    const auto in_tile = [tile](const terrain_patch& patch)
    {
        return patch.tile == tile;
    };
    const uint32_t draws = submit_patches(view, draw, program->native_handle(), state, stencil, [] {}, false, in_tile);
    program->end();
    return draws;
}

auto terrain_renderer::submit_position_only(bgfx::ViewId view,
                                            const terrain_draw& draw,
                                            const asset_handle<gfx::shader>& fragment,
                                            const std::string& fragment_variant,
                                            uint64_t state,
                                            const std::function<void()>& set_values,
                                            bool* is_complete) -> uint32_t
{
    if(is_complete != nullptr)
    {
        *is_complete = false;
    }
    if(!is_wanted_ || !fragment)
    {
        return 0;
    }
    const std::string key = fragment.id() + "#" + fragment_variant;
    auto& program = position_programs_[key];
    if(!program)
    {
        program = std::make_unique<gpu_program>(vertex_shader_, "position", fragment, fragment_variant);
    }
    if(!program->begin())
    {
        return 0;
    }
    const auto any = [](const terrain_patch&)
    {
        return true;
    };
    bool has_room = true;
    const uint32_t draws = submit_patches(view, draw, program->native_handle(), state, BGFX_STENCIL_NONE, set_values, false, any, &has_room);
    program->end();
    if(is_complete != nullptr)
    {
        *is_complete = has_room;
    }
    return draws;
}

auto terrain_renderer::submit_far_canopy(bgfx::ViewId view,
                                         const terrain_draw& draw,
                                         const asset_handle<gfx::shader>& fragment,
                                         uint64_t state,
                                         uint32_t stencil,
                                         const std::function<void()>& set_values,
                                         const std::function<bool(const terrain_patch&)>& include,
                                         bool* is_complete) -> uint32_t
{
    if(is_complete != nullptr)
    {
        *is_complete = false;
    }
    if(!is_wanted_ || !fragment)
    {
        return 0;
    }
    return submit_far_canopy_program(view, draw, get_far_canopy_program(fragment, false), state, stencil, set_values, include, is_complete);
}

auto terrain_renderer::prepare_far_canopy_position(const asset_handle<gfx::shader>& fragment) -> bool
{
    if(!is_wanted_ || !fragment)
    {
        return false;
    }
    auto& program = get_far_canopy_program(fragment, true);
    const bool is_ready = program.begin();
    program.end();
    return is_ready;
}

auto terrain_renderer::submit_far_canopy_position(bgfx::ViewId view,
                                                  const terrain_draw& draw,
                                                  const asset_handle<gfx::shader>& fragment,
                                                  uint64_t state,
                                                  const std::function<void()>& set_values,
                                                  const std::function<bool(const terrain_patch&)>& include,
                                                  bool* is_complete) -> uint32_t
{
    if(is_complete != nullptr)
    {
        *is_complete = false;
    }
    if(!is_wanted_ || !fragment)
    {
        return 0;
    }
    return submit_far_canopy_program(view, draw, get_far_canopy_program(fragment, true), state, BGFX_STENCIL_NONE, set_values, include, is_complete);
}

auto terrain_renderer::get_far_canopy_program(const asset_handle<gfx::shader>& fragment, bool is_position) -> gpu_program&
{
    auto& program = (is_position ? far_canopy_position_programs_ : far_canopy_programs_)[fragment.id()];
    if(!program)
    {
        const char* variant = is_position ? "far_canopy_position" : "far_canopy";
        program = std::make_unique<gpu_program>(vertex_shader_, variant, fragment, gfx::shader::DEFAULT_VARIANT);
    }
    return *program;
}

auto terrain_renderer::submit_far_canopy_program(bgfx::ViewId view,
                                                 const terrain_draw& draw,
                                                 gpu_program& program,
                                                 uint64_t state,
                                                 uint32_t stencil,
                                                 const std::function<void()>& set_values,
                                                 const std::function<bool(const terrain_patch&)>& include,
                                                 bool* is_complete) -> uint32_t
{
    if(!program.begin())
    {
        return 0;
    }
    bool has_room = true;
    const uint32_t draws = submit_patches(view, draw, program.native_handle(), state, stencil, set_values, false, include, &has_room);
    program.end();
    if(is_complete != nullptr)
    {
        *is_complete = has_room;
    }
    return draws;
}

} // namespace unravel
