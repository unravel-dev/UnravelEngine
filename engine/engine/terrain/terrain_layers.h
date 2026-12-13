#pragma once
#include <engine/engine_export.h>

#include <engine/assets/asset_handle.h>
#include <engine/physics/physics_material.h>
#include <filesystem/filesystem.h>
#include <graphics/texture.h>
#include <math/math.h>

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace unravel
{

/// The most layers a terrain has: the control map stores a layer in 5 bits, and the shader's layer table has as many.
constexpr size_t MAX_TERRAIN_LAYERS = 32;

/**
 * @brief One surface a terrain can be painted with: what the Terrain Layers node draws where the control map puts it.
 */
struct terrain_layer
{
    /// The layer's name, which paint modifiers and layer lists show.
    std::string name;
    /// The layer's color; its alpha is its height for the blend between layers (opaque: no height).
    asset_handle<gfx::texture> albedo;
    /// The layer's normal map.
    asset_handle<gfx::texture> normal;
    /// The metres one repeat of the textures covers.
    float size = 4.0f;
    float roughness = 0.85f;
    float normal_strength = 1.0f;
    /// The surface the physics gives where the layer is painted most; empty: the terrain's own physics material.
    asset_handle<physics_material> physics;
    /// Degrees the layer's textures are turned on the ground.
    float rotation = 0.0f;
    /// Hides the repeat of the layer's textures: two reads at offsets that change across the ground, blended. Twice the
    /// reads of the layer.
    bool break_up_tiling = false;
    /// The metres one repeat covers far from the camera, where a small repeat would show as a pattern; 0 keeps Size.
    float far_size = 0.0f;
    /// How far from the camera Far Size has taken over, in metres; it starts blending in at half that.
    float far_distance = 120.0f;
};

/// Whether @p layer repeats over other metres far from the camera: a Far Size set and not its Size.
auto has_far_size(const terrain_layer& layer) -> bool;

/// Whether @p layer reads its textures twice where it is painted: Break Up Tiling, or a Far Size (in its blend).
auto is_read_twice(const terrain_layer& layer) -> bool;

/// The table mg_terrain.sh reads its layers by (u_terrain_layer_params): two entries a layer.
using terrain_layer_params = std::array<math::vec4, MAX_TERRAIN_LAYERS * 2>;

/**
 * @brief The table of @p layers: per layer, (repeats per metre, roughness, normal strength, 1 to break up tiling) and
 * (cosine and sine of the rotation, far repeats per metre or 0, far distance). The entries past the last layer repeat
 * once a metre.
 */
auto make_terrain_layer_params(const std::vector<terrain_layer>& layers) -> terrain_layer_params;

/**
 * @brief The texture arrays a terrain's layers draw from: every layer's color in one array and its normal map in
 * another, a layer of the array per terrain layer.
 *
 * The arrays are filled from the textures' cooked files, mip by mip as they are stored, read on the thread pool: an
 * array holds one size and one format, so the layers take those of the first layer's texture, and a layer whose texture
 * has others (or none) draws a flat stand-in. A layer of an array never needs a texture loaded as an asset.
 */
class terrain_layer_arrays
{
public:
    /// The kind of array: the layers' colors or their normal maps.
    enum class kind : uint8_t
    {
        albedo,
        normal
    };

    /// The hash of what @p layers' arrays are made from: their textures and the versions of those loaded.
    static auto get_key(const std::vector<terrain_layer>& layers) -> uint64_t;

    /// Starts reading @p layers' textures on the thread pool.
    explicit terrain_layer_arrays(const std::vector<terrain_layer>& layers);
    ~terrain_layer_arrays();
    terrain_layer_arrays(const terrain_layer_arrays&) = delete;
    auto operator=(const terrain_layer_arrays&) -> terrain_layer_arrays& = delete;

    /// Makes the arrays once their reads finished; false until they are made. Call from the main thread.
    auto prepare() -> bool;

    /// get_key of the layers the arrays are made from.
    auto get_source_key() const -> uint64_t;

    /// The array of @p which, made by prepare().
    auto get_array(kind which) const -> const gfx::texture::ptr&;

    /// Where the normal array keeps its vector, as the graph's normal maps (0 xyz, 1 xy, 2 x in red and y in alpha).
    auto get_normal_channels() const -> float;

    /// Why layer @p index draws a flat stand-in for its texture of @p which, in full sentences; empty when it draws the
    /// texture, has none of that kind or the arrays are not made yet.
    auto get_problem(size_t index, kind which) const -> const std::string&;

    /// Whether a texture the arrays draw a stand-in for had no compiled file when it was read, and has one now: arrays
    /// made again draw it. Checks the files: call it every so often, not every frame.
    auto has_awaited_compile_arrived() const -> bool;

    /// A layer texture's cooked image as a read of it gave it.
    struct read_image;
    /// One array: its reads, then its texture.
    struct array_state;

private:
    std::vector<std::unique_ptr<array_state>> arrays_;
    /// Per kind, per layer: get_problem.
    std::array<std::vector<std::string>, 2> problems_;
    uint64_t source_key_ = 0;
    float normal_channels_ = 0.0f;
    bool is_made_ = false;
    /// The compiled files of the textures that had none yet when they were read.
    std::vector<fs::path> awaited_files_;
};

} // namespace unravel
