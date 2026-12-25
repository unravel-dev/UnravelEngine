#pragma once
#include <engine/engine_export.h>

#include <engine/assets/asset_handle.h>
#include <engine/ecs/components/basic_component.h>
#include <engine/physics/physics_material.h>
#include <engine/rendering/material.h>
#include <engine/terrain/terrain_bake.h>
#include <engine/terrain/terrain_data.h>
#include <engine/terrain/terrain_layers.h>
#include <engine/terrain/terrain_renderer.h>

#include <graphics/texture.h>
#include <math/math.h>

#include <memory>
#include <string>
#include <tuple>

namespace unravel
{

/**
 * @brief A terrain: a heightfield shaped by the terrain modifiers in its scene (Heightmap and the others), baked into
 * tiles that the renderer, the physics and the height queries read.
 *
 * The terrain's first sample is at the entity's world position; it lies along the world's X and Z axes and ignores
 * the entity's rotation and scale. Its bulk data is not in the component: the bake that matches its modifiers is kept
 * in the compiled cache under get_bake_key, which the component saves, so a scene saves and reloads only the key.
 */
class terrain_component : public component_crtp<terrain_component, owned_component>
{
public:
    /// The grid the terrain is baked to.
    auto get_layout() const -> const terrain_layout&
    {
        return layout_;
    }
    void set_layout(const terrain_layout& layout);

    /// The surface material: a Surface graph. One that needs its own vertex shader draws the default surface here.
    auto get_material() const -> const asset_handle<material>&
    {
        return material_;
    }
    void set_material(const asset_handle<material>& mat)
    {
        material_ = mat;
    }

    auto get_draw_settings() const -> const terrain_draw_settings&
    {
        return draw_settings_;
    }
    void set_draw_settings(const terrain_draw_settings& settings);

    auto get_patch_quads() const -> uint32_t
    {
        return draw_settings_.patch_quads;
    }
    void set_patch_quads(uint32_t quads);
    auto get_detail_distance() const -> float
    {
        return draw_settings_.detail_distance;
    }
    void set_detail_distance(float distance);

    /// The surfaces the terrain can be painted with, which a material with Terrain Layers draws: at most
    /// MAX_TERRAIN_LAYERS.
    auto get_layers() const -> const std::vector<terrain_layer>&
    {
        return layers_;
    }
    void set_layers(const std::vector<terrain_layer>& layers);

    bool casts_shadows = true;
    /// The terrain collides while playing.
    bool collision = true;

    auto get_physics_material() const -> const asset_handle<physics_material>&
    {
        return physics_material_;
    }
    /// The physics material of the ground where layer @p layer is painted most: the layer's own, else the terrain's.
    auto get_layer_physics_material(uint32_t layer) const -> const asset_handle<physics_material>&;
    /// Per layer, the surface get_layer_physics_material names; empty when no layer has a material of its own. Waits
    /// for materials still loading.
    auto get_layer_surfaces() const -> std::vector<physics_material>;
    void set_physics_material(const asset_handle<physics_material>& mat)
    {
        physics_material_ = mat;
    }

    /// The content hash of the bake the terrain uses: 0 before its first bake.
    auto get_bake_key() const -> uint64_t
    {
        return bake_key_;
    }
    void set_bake_key(uint64_t key)
    {
        bake_key_ = key;
    }

    /// The baked terrain matching the bake key, once the terrain system found it; null before.
    auto get_data() const -> const std::shared_ptr<const terrain_data>&
    {
        return data_;
    }
    void set_data(std::shared_ptr<const terrain_data> data)
    {
        data_ = std::move(data);
    }

    /// The world position of the terrain's first sample at height 0: the entity's translation.
    auto get_origin() const -> math::vec3;

    /// The matrix from the terrain's space (its baked data's: the first sample at height 0 is its origin) to world.
    auto get_terrain_to_world() const -> math::mat4;

    /// World @p position in the terrain's space.
    auto to_terrain_space(const math::vec3& position) const -> math::vec3;

    /// The terrain's world box: its extent and its height range, from its baked data or, before a bake, its layout.
    auto get_world_bounds() const -> math::bbox;

    /// The world height of the surface at world @p position's x and z; none outside the terrain, over a hole, or
    /// before a bake.
    auto sample_height(const math::vec3& position) const -> hpp::optional<float>;

    /// The surface's unit normal at world @p position's x and z; up outside the terrain or before a bake.
    auto sample_normal(const math::vec3& position) const -> math::vec3;

    /// The layer painted most at world @p position's x and z, as the physics reads it: what a cast's hit on the terrain
    /// struck. None outside the terrain, over a hole, or before a bake.
    auto sample_layer(const math::vec3& position) const -> hpp::optional<uint32_t>;

private:
    terrain_layout layout_;
    asset_handle<material> material_;
    terrain_draw_settings draw_settings_;
    std::vector<terrain_layer> layers_;
    asset_handle<physics_material> physics_material_;
    uint64_t bake_key_ = 0;
    std::shared_ptr<const terrain_data> data_;
};

/**
 * @brief What every terrain modifier has: where it sits in the order the modifiers apply, and whether it applies.
 *
 * A modifier shapes the terrain whose extent holds the modifier's entity, in its scene. Modifiers apply in the order of
 * their Order value, lowest first, and in entity order where it is the same: a later one works on what the earlier
 * ones left.
 */
struct terrain_modifier_settings
{
    bool enabled = true;
    /// Where it applies among the terrain's modifiers: lower first.
    float order = 0.0f;
};

/**
 * @brief A terrain modifier that sets heights from a grey image: its black at Height Offset, its white at Height Offset
 * plus Height Scale, over a rectangle of Size metres centred on the entity, the image's top row at the rectangle's far
 * edge (greatest Z). A 16-bit PNG or an EXR keeps the image's full precision.
 *
 * The image is read from its source file when the terrain is baked, in edit mode and by a deploy; a deployed game
 * ships the baked terrain, not the image.
 */
class terrain_heightmap_component : public component_crtp<terrain_heightmap_component, owned_component>
{
public:
    terrain_modifier_settings modifier;
    asset_handle<gfx::texture> heightmap;
    /// The rectangle's extent across X and Z, in metres.
    math::vec2 size{512.0f, 512.0f};
    /// The height of the image's black, in metres above the terrain's entity.
    float height_offset = 0.0f;
    /// The height of the image's white above its black, in metres.
    float height_scale = 100.0f;
    /// How its heights meet the heights before it: Replace sets them, Add raises them by the image (a sculpt layer),
    /// Max only raises and Min only lowers (stamps).
    terrain_height_blend blend = terrain_height_blend::replace;
    /// The metres inside the rectangle's edge over which it fades in.
    float falloff = 0.0f;
};

/// What a Flatten modifier does with the ground under it.
enum class terrain_flatten_mode : uint8_t
{
    /// Sets the ground to its height.
    flatten,
    /// Raises the ground below its height to it.
    raise,
    /// Lowers the ground above its height to it.
    lower
};

/**
 * @brief A terrain modifier that brings the ground over a rectangle of Size metres, centred on the entity, to the
 * entity's height: a building's pad, a road's bed, a pit. It fades in over Falloff metres inside the edge.
 */
class terrain_flatten_component : public component_crtp<terrain_flatten_component, owned_component>
{
public:
    terrain_modifier_settings modifier;
    math::vec2 size{32.0f, 32.0f};
    terrain_flatten_mode mode = terrain_flatten_mode::flatten;
    float falloff = 4.0f;
};

/**
 * @brief A terrain modifier that adds fractal noise over a rectangle of Size metres centred on the entity: rough ground,
 * dunes, rolling hills. The noise is fixed to the terrain, so moving the entity moves only the rectangle.
 */
class terrain_noise_component : public component_crtp<terrain_noise_component, owned_component>
{
public:
    terrain_modifier_settings modifier;
    math::vec2 size{128.0f, 128.0f};
    terrain_noise_settings noise;
};

/**
 * @brief A terrain modifier that cuts holes over a rectangle of Size metres centred on the entity, where its mask is
 * white, or everywhere in it without one: a cave mouth or a well that a mesh then fills.
 */
class terrain_hole_component : public component_crtp<terrain_hole_component, owned_component>
{
public:
    terrain_modifier_settings modifier;
    math::vec2 size{4.0f, 4.0f};
    asset_handle<gfx::texture> mask;
};

/**
 * @brief A terrain modifier that paints one of the terrain's layers over a rectangle of Size metres centred on the
 * entity: by a weight image (its red channel, white full weight, its top row at the far edge) when it has one, else
 * evenly, fading out over Falloff metres inside the edge. The layers painted before give way by the same share.
 */
class terrain_paint_component : public component_crtp<terrain_paint_component, owned_component>
{
public:
    terrain_modifier_settings modifier;
    /// The terrain layer it paints, from 0.
    uint32_t layer = 1;
    asset_handle<gfx::texture> weight_map;
    math::vec2 size{64.0f, 64.0f};
    /// 0 to 1.
    float strength = 1.0f;
    float falloff = 8.0f;
};

/// The terrain modifiers: what shapes and paints a terrain in edit mode. A deploy ships its terrains baked and cooks
/// these out of the scenes and prefabs it ships, so the images only they read stay behind.
using terrain_modifier_components = std::tuple<terrain_heightmap_component,
                                               terrain_paint_component,
                                               terrain_flatten_component,
                                               terrain_noise_component,
                                               terrain_hole_component>;

} // namespace unravel
