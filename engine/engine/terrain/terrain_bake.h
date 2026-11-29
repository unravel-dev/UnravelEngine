#pragma once

#include "terrain_data.h"

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace unravel
{

/**
 * @brief A rectangle of a terrain's local x and z, in metres.
 */
struct terrain_area
{
    math::vec2 min{0.0f};
    math::vec2 max{0.0f};

    auto is_empty() const -> bool
    {
        return !(max.x > min.x && max.y > min.y);
    }

    auto contains(const math::vec2& point) const -> bool
    {
        return point.x >= min.x && point.y >= min.y && point.x <= max.x && point.y <= max.y;
    }
};

/**
 * @brief The heights and holes of a rectangle of a terrain's samples while a bake shapes them.
 *
 * Sample (x, z) of the field is the terrain's sample (origin_x + x, origin_z + z); the field may reach past the
 * terrain's edge, where the bake repeats the edge.
 */
struct terrain_field
{
    int32_t origin_x = 0;
    int32_t origin_z = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    float sample_spacing = 1.0f;
    /// width by height heights in metres, row by row along z.
    std::vector<float> heights;
    /// One byte per quad of the field, (width - 1) by (height - 1), non-zero for a hole.
    std::vector<uint8_t> holes;
    /**
     * The paint weights of layers 1 and up, by layer, each width by height numbers from 0 to 1, made when a modifier
     * first paints the layer (paint); empty for a layer nothing painted. Layer 0 holds what the others leave.
     */
    std::vector<std::vector<float>> layer_weights;

    /// Paints layer @p layer over sample (@p x, @p z) by @p amount (0 to 1): every other layer gives way by that share.
    void paint(uint32_t layer, uint32_t x, uint32_t z, float amount);

    /// The weight of layer @p layer at sample (@p x, @p z).
    auto get_weight(uint32_t layer, uint32_t x, uint32_t z) const -> float;

    /// The terrain's local x and z of field sample (@p x, @p z).
    auto get_position(uint32_t x, uint32_t z) const -> math::vec2
    {
        return {float(origin_x + int32_t(x)) * sample_spacing, float(origin_z + int32_t(z)) * sample_spacing};
    }

    auto at(uint32_t x, uint32_t z) -> float&
    {
        return heights[size_t(z) * width + x];
    }

    auto at(uint32_t x, uint32_t z) const -> float
    {
        return heights[size_t(z) * width + x];
    }

    /// The samples of the field inside @p area, as first and one-past-last indices; empty when none are.
    struct sample_range
    {
        uint32_t x0 = 0;
        uint32_t x1 = 0;
        uint32_t z0 = 0;
        uint32_t z1 = 0;

        auto is_empty() const -> bool
        {
            return x0 >= x1 || z0 >= z1;
        }
    };
    auto get_samples_in(const terrain_area& area) const -> sample_range;
};

class terrain_image_cache;
struct terrain_image;

/**
 * @brief One modifier's work, taken from its component on the main thread and run by a bake on worker threads.
 *
 * Its result at a sample depends on the sample's position and on what the modifiers before it left there, never on
 * which tile is being baked: the same sample in two tiles' borders comes out the same, so seams match.
 */
class terrain_modifier_op
{
public:
    virtual ~terrain_modifier_op() = default;

    /// Reads what the modifier samples (its images) through @p images, on the bake's thread, before get_key and apply.
    virtual void prepare(terrain_image_cache& images)
    {
        (void)images;
    }

    /// The rectangle of the terrain's local x and z the modifier can change.
    virtual auto get_area() const -> terrain_area = 0;

    /// Changes the field's samples inside get_area.
    virtual void apply(terrain_field& field) const = 0;

    /// A hash of everything apply reads: its settings, its placement and the contents of what it samples.
    virtual auto get_key() const -> uint64_t = 0;

    /// The image it samples over get_area; null for a modifier without one.
    virtual auto get_image() const -> const terrain_image*
    {
        return nullptr;
    }

    /// get_key without the image's contents: two modifiers that differ only by their images' values have the same.
    virtual auto get_settings_key() const -> uint64_t
    {
        return get_key();
    }
};

/// A grey image a modifier samples, values from 0 to 1, row 0 at the far edge (greatest z).
struct terrain_image
{
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<float> values;
    /// A hash of the values.
    uint64_t key = 0;

    auto is_valid() const -> bool
    {
        return width > 0 && height > 0 && values.size() == size_t(width) * height;
    }

    /// The value at @p uv (0..1 across, 0..1 from the near edge to the far one), bilinear, clamped to the edges.
    auto sample(const math::vec2& uv) const -> float;
};

/**
 * @brief Reads the image file at @p path as a terrain_image: 8 or 16-bit PNG, EXR, and the other formats bimg decodes,
 * their first channel. Null when the file is missing or does not decode.
 */
auto load_terrain_image(const fs::path& path) -> std::shared_ptr<const terrain_image>;

/// The key of @p image's values: two images with the same values have the same key, whether read or made.
auto compute_terrain_image_key(const terrain_image& image) -> uint64_t;

/**
 * @brief The images bakes read, each decoded once while its file keeps its size and time. Safe to use from several
 * bakes at once.
 */
class terrain_image_cache
{
public:
    /// The image of the file at @p path (absolute): the one pinned for it, else the file's; null when it is missing or
    /// does not decode.
    auto get(const fs::path& path) -> std::shared_ptr<const terrain_image>;

    /// Gives bakes @p image in place of the file at @p path until it is unpinned: an image the editor's brushes change
    /// faster than its file is written.
    void pin(const fs::path& path, std::shared_ptr<const terrain_image> image);
    void unpin(const fs::path& path);
    /// The image pinned for @p path; null without one.
    auto find_pinned(const fs::path& path) const -> std::shared_ptr<const terrain_image>;

private:
    struct entry
    {
        fs::file_time_type time{};
        uintmax_t size = 0;
        std::shared_ptr<const terrain_image> image;
    };
    mutable std::mutex mutex_;
    std::unordered_map<std::string, entry> entries_;
    std::unordered_map<std::string, std::shared_ptr<const terrain_image>> pinned_;
};

/// How a modifier's heights meet the heights the modifiers before it left.
enum class terrain_height_blend : uint8_t
{
    /// Its heights replace them.
    replace,
    /// Its heights are added to them.
    add,
    /// The higher of the two: it only raises.
    max,
    /// The lower of the two: it only lowers.
    min
};

/// @p before met by @p value as @p blend says, by the modifier's share @p weight (0 to 1).
auto blend_terrain_height(float before, float value, terrain_height_blend blend, float weight) -> float;

/// The share of a modifier over @p area at @p position: 1 inside, fading to 0 over @p falloff metres inside the edge.
auto get_terrain_area_weight(const terrain_area& area, float falloff, const math::vec2& position) -> float;

/// What a heightmap modifier does with its image.
struct terrain_heightmap_settings
{
    /// The height of the image's 0, and its 1 above it, in metres.
    float height_offset = 0.0f;
    float height_scale = 1.0f;
    terrain_height_blend blend = terrain_height_blend::replace;
    /// The metres inside the area's edge over which it fades in.
    float falloff = 0.0f;
};

/**
 * @brief Heights from a grey image over its area: the image's 0 at Height Offset, its 1 at Height Offset + Height
 * Scale, met with the heights before as its blend says (a stamp raises with Max, a sculpt layer adds its deltas).
 */
class terrain_heightmap_op final : public terrain_modifier_op
{
public:
    /// A heightmap whose image prepare reads from the file at @p image_path (absolute).
    terrain_heightmap_op(fs::path image_path, const terrain_area& area, const terrain_heightmap_settings& settings);
    /// A heightmap of an image already in memory.
    terrain_heightmap_op(std::shared_ptr<const terrain_image> image, const terrain_area& area, const terrain_heightmap_settings& settings);

    void prepare(terrain_image_cache& images) override;
    auto get_area() const -> terrain_area override;
    void apply(terrain_field& field) const override;
    auto get_key() const -> uint64_t override;
    auto get_image() const -> const terrain_image* override;
    auto get_settings_key() const -> uint64_t override;

private:
    fs::path image_path_;
    std::shared_ptr<const terrain_image> image_;
    terrain_area area_;
    terrain_heightmap_settings settings_;
};

/// One height over an area, met with the heights before as its blend says: flat ground, a raised pad, a cut.
class terrain_flatten_op final : public terrain_modifier_op
{
public:
    terrain_flatten_op(const terrain_area& area, float height, terrain_height_blend blend, float falloff);

    auto get_area() const -> terrain_area override;
    void apply(terrain_field& field) const override;
    auto get_key() const -> uint64_t override;

private:
    terrain_area area_;
    float height_ = 0.0f;
    terrain_height_blend blend_ = terrain_height_blend::replace;
    float falloff_ = 0.0f;
};

/// What a noise modifier adds.
struct terrain_noise_settings
{
    /// The highest the noise reaches above and below 0, in metres.
    float amplitude = 4.0f;
    /// The size of its largest features, in metres.
    float wavelength = 32.0f;
    /// Layers of finer noise, each half the size and height of the one before.
    uint32_t octaves = 4;
    uint32_t seed = 0;
    float falloff = 0.0f;
};

/// Fractal noise added over an area: the same at a place whatever the tile, so seams match.
class terrain_noise_op final : public terrain_modifier_op
{
public:
    terrain_noise_op(const terrain_area& area, const terrain_noise_settings& settings);

    auto get_area() const -> terrain_area override;
    void apply(terrain_field& field) const override;
    auto get_key() const -> uint64_t override;

    /// The noise at terrain-local @p position, -1 to 1 before the amplitude.
    static auto sample(const terrain_noise_settings& settings, const math::vec2& position) -> float;

private:
    terrain_area area_;
    terrain_noise_settings settings_;
};

/// Holes over an area: every quad whose centre lies in it, where its mask (when it has one) is at least half white.
class terrain_hole_op final : public terrain_modifier_op
{
public:
    /// Holes by the mask image at @p image_path (absolute), or over the whole area when it is empty.
    terrain_hole_op(fs::path image_path, const terrain_area& area);
    terrain_hole_op(std::shared_ptr<const terrain_image> image, const terrain_area& area);

    void prepare(terrain_image_cache& images) override;
    auto get_area() const -> terrain_area override;
    void apply(terrain_field& field) const override;
    auto get_key() const -> uint64_t override;
    auto get_image() const -> const terrain_image* override;
    auto get_settings_key() const -> uint64_t override;

private:
    fs::path image_path_;
    std::shared_ptr<const terrain_image> image_;
    terrain_area area_;
};

/// What a paint modifier paints: which layer, how strongly, and how it fades at the edge of its area.
struct terrain_paint_settings
{
    uint32_t layer = 0;
    /// 0 to 1: the share of the layer at full weight.
    float strength = 1.0f;
    /// The metres over which the paint fades out inside the area's edge.
    float falloff = 0.0f;
};

/**
 * @brief Paints a layer over an area: by a weight image (its red channel, white full weight) when it has one, else
 * evenly; the other layers give way by the same share.
 */
class terrain_paint_op final : public terrain_modifier_op
{
public:
    /// A paint whose weight image prepare reads from the file at @p image_path (absolute; empty paints evenly).
    terrain_paint_op(fs::path image_path, const terrain_area& area, const terrain_paint_settings& settings);
    /// A paint of a weight image already in memory (null paints evenly).
    terrain_paint_op(std::shared_ptr<const terrain_image> image, const terrain_area& area, const terrain_paint_settings& settings);

    void prepare(terrain_image_cache& images) override;
    auto get_area() const -> terrain_area override;
    void apply(terrain_field& field) const override;
    auto get_key() const -> uint64_t override;
    auto get_image() const -> const terrain_image* override;
    auto get_settings_key() const -> uint64_t override;

private:
    fs::path image_path_;
    std::shared_ptr<const terrain_image> image_;
    terrain_area area_;
    terrain_paint_settings settings_;
};

/// What one bake of a terrain evaluates.
struct terrain_bake_input
{
    terrain_layout layout;
    /// The modifiers, in the order they apply, prepared (terrain_modifier_op::prepare) before the key and the bake.
    std::vector<std::shared_ptr<terrain_modifier_op>> modifiers;
    /// Whether the tiles get Box3D height fields (terrain_tile::box3d_height_field). Not part of the bake's key: the
    /// terrain is the same whichever physics reads it (match_terrain_contents).
    bool cook_box3d = true;
};

/// Prepares every modifier of @p input: reads what they sample through @p images.
void prepare_terrain_bake_input(terrain_bake_input& input, terrain_image_cache& images);

/// The content hash of what @p input bakes: its layout, its modifiers in order, the format version and the cook.
auto compute_terrain_bake_key(const terrain_bake_input& input) -> uint64_t;

/**
 * @brief Bakes @p input into a terrain: every tile evaluated from the modifiers, its height atlas filtered over the
 * whole terrain, its node bounds, holes and collision. Tiles run in parallel when @p parallel is set.
 */
auto bake_terrain(const terrain_bake_input& input, bool parallel = true) -> std::shared_ptr<terrain_data>;

/**
 * @brief The areas where @p next bakes differently from @p previous (both prepared): those of each modifier that
 * differs at its place in the order, where it was and where it is. None when everything does (another layout).
 */
auto find_changed_terrain_areas(const terrain_bake_input& previous, const terrain_bake_input& next)
    -> hpp::optional<std::vector<terrain_area>>;

/**
 * @brief bake_terrain that bakes again only the tiles @p changed reaches (with the samples their fields read past their
 * edges) and takes the others from @p previous, the bake of the same layout before the change: what a full bake would
 * make, sooner. Without @p previous, or of another layout, it bakes every tile.
 */
auto rebake_terrain(const terrain_bake_input& input,
                    const std::shared_ptr<const terrain_data>& previous,
                    const std::vector<terrain_area>& changed,
                    bool parallel = true) -> std::shared_ptr<terrain_data>;

} // namespace unravel
