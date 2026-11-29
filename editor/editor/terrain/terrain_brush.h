#pragma once

#include <context/context.hpp>
#include <engine/terrain/terrain_bake.h>

#include <entt/entity/handle.hpp>
#include <filesystem/filesystem.h>
#include <hpp/optional.hpp>
#include <math/math.h>

#include <chrono>
#include <map>
#include <set>
#include <memory>
#include <string>
#include <vector>

namespace unravel
{

/// What a terrain brush does where it is dragged.
enum class terrain_brush_mode : uint8_t
{
    /// Raises the ground.
    raise,
    /// Lowers the ground.
    lower,
    /// Evens the ground out toward its surroundings.
    smooth,
    /// Brings the ground to the height where the stroke started, or steps it into terraces.
    flatten,
    /// Paints one of the terrain's layers.
    paint,
    /// Cuts holes in the ground, for a cave mouth a mesh then fills.
    hole,
    /// Lets ground steeper than a slope slide down until it rests at it, as loose rock and soil do.
    erode,
    /// Lays a straight slope from where the stroke started to where it ends.
    ramp,
    /// Roughens the ground with bumps fixed to the terrain.
    noise,
};

/// A terrain brush: what it does and how big, strong and sharp-edged it is.
struct terrain_brush_settings
{
    terrain_brush_mode mode = terrain_brush_mode::raise;
    /// Metres.
    float radius = 8.0f;
    /// 0 to 1: how fast the brush works.
    float strength = 0.5f;
    /// 0 to 1: the share of the radius the brush works at full strength in before it fades out.
    float hardness = 0.5f;
    /// The terrain layer a paint brush paints, from 0.
    uint32_t layer = 1;
    /// Flatten: 0 brings the ground to the height where the stroke started; above 0 steps it into terraces this many
    /// metres apart.
    float terrace_step = 0.0f;
    /// Erode: the steepest slope the ground keeps, in degrees.
    float talus_angle = 35.0f;
    /// Noise: the size of the largest bumps, in metres.
    float noise_size = 8.0f;
    /// The brush works the other way while held: lowers instead of raising, fills holes instead of cutting them, takes
    /// paint away instead of adding it.
    bool invert = false;
};

/**
 * @class terrain_brush_service
 * @brief Sculpts and paints terrains: each terrain gets a sculpt layer (a Terrain Heightmap modifier that adds an EXR
 * of height changes, one pixel a sample) and a paint layer per terrain layer painted (a Terrain Paint modifier with a
 * PNG of its weights), made at their first stroke in the project's data folder.
 *
 * A stroke changes the images in memory and pins them in the bake's image cache, so the terrain follows the brush
 * before anything is written; the stroke's end writes the files and takes one undo step.
 */
class terrain_brush_service
{
public:
    auto init(rtti::context& ctx) -> bool;
    auto deinit(rtti::context& ctx) -> bool;

    /**
     * @brief Works @p brush at world @p point on @p terrain for @p seconds of a held stroke (a click is a short one).
     * The first call of a stroke starts it.
     * @return False when the terrain cannot be edited (not baked yet, the point off it).
     */
    auto apply(rtti::context& ctx, entt::handle terrain, const terrain_brush_settings& brush, const math::vec3& point, float seconds)
        -> bool;

    /// Ends the stroke: writes the images it changed and takes its undo step.
    void end_stroke(rtti::context& ctx);

    /// Whether a stroke is under way.
    auto is_in_stroke() const -> bool
    {
        return in_stroke_;
    }

    /// The brush the Scene view's terrain tool uses.
    terrain_brush_settings settings;
    /// The Scene view's terrain tool is on: dragging over the selected terrain sculpts or paints it.
    bool is_tool_active = false;

    /// The key of the sculpt layer image of the terrain whose id is @p terrain_id.
    static auto get_sculpt_key(const std::string& terrain_id) -> std::string;
    /// The key of the paint layer image of layer @p layer of the terrain whose id is @p terrain_id.
    static auto get_paint_key(const std::string& terrain_id, uint32_t layer) -> std::string;
    /// The key of the hole layer image of the terrain whose id is @p terrain_id.
    static auto get_hole_key(const std::string& terrain_id) -> std::string;

    /// Where the current ramp stroke started (world), while one is under way.
    auto get_ramp_start() const -> hpp::optional<math::vec3>;

    /**
     * @brief Whether a new stroke can start: the terrain bakes caught up with the last stroke's images, so the heights a
     * stroke works from include them. A stroke started earlier would work on the ground as it was before.
     */
    auto is_ready_for_stroke(rtti::context& ctx) const -> bool;

private:
    /// A rectangle of pixels of an image: what one stroke changed of it.
    struct pixel_box
    {
        uint32_t x0 = 0;
        uint32_t y0 = 0;
        uint32_t x1 = 0;
        uint32_t y1 = 0;
        bool is_empty = true;

        /// Grows the box to hold pixels x0..x1 by y0..y1.
        void add(uint32_t from_x, uint32_t from_y, uint32_t to_x, uint32_t to_y);
    };

    /// An image the brushes change: a sculpt layer (metres, EXR), a paint layer (0 to 1, PNG) or a hole layer (white
    /// where a hole is, PNG).
    struct edit_image
    {
        std::string key;
        fs::path path;
        bool is_heights = false;
        /// A hole layer: white where a hole is.
        bool is_holes = false;
        /// The values the brushes change.
        std::shared_ptr<terrain_image> image;
        /// The values at the stroke's start: what the stroke's heights read, and its undo step's old values.
        std::shared_ptr<const terrain_image> before;
        /// The pixels the stroke changed: the undo step keeps them alone.
        pixel_box changed;
        bool is_changed = false;
        /// When the image was last pinned for the bake.
        std::chrono::steady_clock::time_point pinned{};
    };

    /// The sculpt layer of @p terrain, made with its modifier when it has none.
    auto get_sculpt_image(rtti::context& ctx, entt::handle terrain) -> edit_image*;
    /// The paint layer of @p layer of @p terrain, made with its modifier when it has none.
    auto get_paint_image(rtti::context& ctx, entt::handle terrain, uint32_t layer) -> edit_image*;
    /// The hole layer of @p terrain, made with its modifier when it has none.
    auto get_hole_image(rtti::context& ctx, entt::handle terrain) -> edit_image*;
    /// The brush layer modifier of type Modifier among @p terrain's children whose image (@p image_of) is @p key; a
    /// child reading another terrain's brush image of the same kind takes a copy of it as @p key first. Null when none.
    template<typename Modifier, typename ImageOf>
    auto find_brush_layer(rtti::context& ctx, entt::handle terrain, const std::string& key, ImageOf image_of) -> Modifier*;
    /// Whether a brush layer of @p size still covers @p terrain: the layout may have changed since it was made.
    auto fits_layout(const math::vec2& size, entt::handle terrain, const std::string& key) -> bool;
    /// Logs @p reason the first time the brush leaves @p key alone; true.
    auto is_refused(const std::string& key, const std::string& reason) -> bool;
    /// The image @p brush changes on @p terrain.
    auto get_target_image(rtti::context& ctx, entt::handle terrain, const terrain_brush_settings& brush) -> edit_image*;
    /// The terrain's other paint layers, which give way to the one @p brush paints.
    auto get_other_paint_images(entt::handle terrain, const terrain_brush_settings& brush) -> std::vector<edit_image*>;
    /// Lays the ramp from the stroke's start to world @p point into @p target, over what it held before the stroke.
    void apply_ramp(edit_image& target, const terrain_brush_settings& brush, const math::vec3& origin, const math::vec3& point);
    /// The image of @p key, read from its file or made blank for @p terrain; null when its file holds another size than
    /// the terrain's samples (the layout changed since), which the brush leaves alone.
    auto get_image(entt::handle terrain, const std::string& key, bool is_heights) -> edit_image*;
    /// Hands @p image's values to the bake: at most every so often unless @p now.
    void pin(rtti::context& ctx, edit_image& image, bool now);

    std::map<std::string, edit_image> images_;
    bool in_stroke_ = false;
    /// The height a flatten stroke brings the ground to.
    float flatten_height_ = 0.0f;
    /// Where a ramp stroke started: terrain-local x and z, and the ground's height there.
    math::vec3 ramp_start_{0.0f};
    /// The world position of the terrain a ramp stroke works on.
    math::vec3 ramp_origin_{0.0f};
    /// The pixels the ramp laid last: put back to their old values before it is laid again.
    pixel_box ramp_box_;
    /// The bake service's check count when the brush last handed it images (terrain_bake_service::get_check_count).
    uint64_t pinned_check_ = 0;
    /// The images the brush left alone and said so.
    std::set<std::string> refused_;
    /// The terrain's bake when the stroke started: with the sculpt layer's change since, its heights now.
    std::shared_ptr<const terrain_data> stroke_data_;
};

/// Writes @p image to the file at @p path: an EXR of its values in metres, or a grey PNG of its 0 to 1 values.
auto save_terrain_brush_image(const fs::path& path, const terrain_image& image, bool is_heights) -> bool;

/**
 * @brief Writes the heights of @p data, one pixel a sample, to an EXR at @p path: metres above the terrain's entity, its
 * top row the terrain's far edge, as a Terrain Heightmap modifier reads it back.
 */
auto export_terrain_heights(const terrain_data& data, const fs::path& path) -> bool;

} // namespace unravel
