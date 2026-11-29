#include "terrain_brush.h"
#include "terrain_bake_service.h"

#include <editor/editing/editing_manager.h>

#include <engine/assets/asset_manager.h>
#include <engine/assets/impl/asset_writer.h>
#include <engine/engine.h>
#include <engine/play_mode.h>
#include <engine/terrain/terrain_modifiers.h>
#include <engine/ecs/components/id_component.h>
#include <engine/ecs/components/transform_component.h>
#include <engine/ecs/scene.h>
#include <engine/terrain/ecs/components/terrain_component.h>

#include <graphics/texture.h>
#include <logging/logging.h>

#include <bimg/bimg.h>
#include <bx/file.h>

#include <algorithm>
#include <cmath>

namespace unravel
{

namespace
{
/// The folder the brushes' images go in.
constexpr const char* BRUSH_IMAGE_FOLDER = "app:/data/Terrain Layers/";
/// Where the brushes' layers sit among a terrain's modifiers: after the ones that shape it.
constexpr float SCULPT_LAYER_ORDER = 1000.0f;
constexpr float PAINT_LAYER_ORDER = 2000.0f;
constexpr float HOLE_LAYER_ORDER = 3000.0f;
/// How fast a full-strength raise or lower moves the ground, in metres a second.
constexpr float SCULPT_SPEED = 10.0f;
/// How much of the way to its target a full-strength smooth, flatten or paint goes in a second.
constexpr float BLEND_SPEED = 4.0f;
/// How much of the ground steeper than the talus slope a full-strength erode moves in a second.
constexpr float ERODE_SPEED = 6.0f;
/// How many times a dab of the erode brush lets the ground slide.
constexpr int ERODE_PASSES = 4;
/// How often a stroke hands its images to the bake.
constexpr std::chrono::milliseconds PIN_INTERVAL{50};

/// The id of @p entity as text: what its brush images are named by.
auto get_entity_id_text(entt::handle entity) -> std::string
{
    const auto* id = entity.try_get<id_component>();
    return id != nullptr ? hpp::to_string(id->id) : std::string{};
}

/// A copy of @p image with its key: what the bake reads while the original goes on changing.
auto make_snapshot(const terrain_image& image) -> std::shared_ptr<terrain_image>
{
    auto snapshot = std::make_shared<terrain_image>(image);
    snapshot->key = compute_terrain_image_key(*snapshot);
    return snapshot;
}

/// The share of a brush at distance @p d (0 at its centre, 1 at its edge) for @p hardness.
auto get_brush_falloff(float d, float hardness) -> float
{
    if(d >= 1.0f)
    {
        return 0.0f;
    }
    const float h = std::clamp(hardness, 0.0f, 0.999f);
    if(d <= h)
    {
        return 1.0f;
    }
    const float t = (d - h) / (1.0f - h);
    return 1.0f - t * t * (3.0f - 2.0f * t);
}

/// Whether @p key is a brush image of the same kind as @p own_key (" Sculpt.exr", " Paint 2.png", " Holes.png") made
/// for another terrain: a duplicated terrain's layer that still reads the original's file.
auto is_other_terrains_brush_image(const std::string& key, const std::string& own_key) -> bool
{
    const std::string folder = BRUSH_IMAGE_FOLDER;
    const size_t id_end = own_key.find(' ', folder.size());
    if(id_end == std::string::npos || key == own_key || key.rfind(folder, 0) != 0)
    {
        return false;
    }
    const std::string suffix = own_key.substr(id_end);
    return key.size() > suffix.size() && key.compare(key.size() - suffix.size(), suffix.size(), suffix) == 0;
}

/// Writes @p image into the file at @p path as it stands, without the atomic replace.
auto write_brush_image_file(const fs::path& path, const terrain_image& image, bool is_heights) -> bool
{
    bx::FileWriter writer;
    bx::Error err;
    if(!bx::open(&writer, bx::FilePath(path.string().c_str()), false, &err))
    {
        return false;
    }
    if(is_heights)
    {
        std::vector<float> rgba(image.values.size() * 4, 0.0f);
        for(size_t i = 0; i < image.values.size(); ++i)
        {
            rgba[i * 4] = image.values[i];
            rgba[i * 4 + 3] = 1.0f;
        }
        bimg::imageWriteExr(&writer, image.width, image.height, image.width * 16, rgba.data(), bimg::TextureFormat::RGBA32F, false, &err);
    }
    else
    {
        std::vector<uint8_t> rgba(image.values.size() * 4, 255);
        for(size_t i = 0; i < image.values.size(); ++i)
        {
            const auto grey = uint8_t(std::lround(std::clamp(image.values[i], 0.0f, 1.0f) * 255.0f));
            rgba[i * 4] = grey;
            rgba[i * 4 + 1] = grey;
            rgba[i * 4 + 2] = grey;
        }
        bimg::imageWritePng(&writer, image.width, image.height, image.width * 4, rgba.data(), bimg::TextureFormat::RGBA8, false, &err);
    }
    bx::close(&writer);
    return err.isOk();
}

/// The asset of the brush image @p key, just written: deferred, since the bake reads the file itself and the asset has
/// no compiled file until the watcher compiles it.
auto get_brush_image_asset(rtti::context& ctx, const std::string& key) -> asset_handle<gfx::texture>
{
    return ctx.get_cached<asset_manager>().get_asset<gfx::texture>(key, load_flags::standard, load_mode::deferred);
}

/// The world position of the centre of @p layout's terrain at @p origin, at the origin's height.
auto get_terrain_centre(const terrain_layout& layout, const math::vec3& origin) -> math::vec3
{
    const math::vec2 size = layout.get_size();
    return origin + math::vec3(size.x * 0.5f, 0.0f, size.y * 0.5f);
}

/// The distance from @p p to the segment from @p a to @p b, and how far along it the closest point lies (0 to 1).
auto get_segment_distance(const math::vec2& p, const math::vec2& a, const math::vec2& b, float& along) -> float
{
    const math::vec2 ab = b - a;
    const float length_squared = math::dot(ab, ab);
    along = length_squared > 0.0f ? std::clamp(math::dot(p - a, ab) / length_squared, 0.0f, 1.0f) : 0.0f;
    return math::length(p - (a + ab * along));
}

/// The samples a brush of @p radius_samples around @p centre covers, clamped to an image of @p width by @p height.
struct sample_range
{
    uint32_t x0 = 0;
    uint32_t x1 = 0;
    uint32_t z0 = 0;
    uint32_t z1 = 0;
};

auto get_sample_range(const math::vec2& from, const math::vec2& to, float radius, uint32_t width, uint32_t height) -> sample_range
{
    const math::vec2 low = math::min(from, to) - radius;
    const math::vec2 high = math::max(from, to) + radius;
    sample_range range;
    range.x0 = uint32_t(std::clamp(std::floor(low.x), 0.0f, float(width - 1)));
    range.x1 = uint32_t(std::clamp(std::ceil(high.x), 0.0f, float(width - 1)));
    range.z0 = uint32_t(std::clamp(std::floor(low.y), 0.0f, float(height - 1)));
    range.z1 = uint32_t(std::clamp(std::ceil(high.y), 0.0f, float(height - 1)));
    return range;
}

/// The pixels of @p image inside @p box, row by row.
auto copy_pixels(const terrain_image& image, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1) -> std::vector<float>
{
    std::vector<float> pixels;
    pixels.reserve(size_t(x1 - x0 + 1) * (y1 - y0 + 1));
    for(uint32_t y = y0; y <= y1; ++y)
    {
        const auto row = image.values.begin() + std::ptrdiff_t(size_t(y) * image.width);
        pixels.insert(pixels.end(), row + x0, row + x1 + 1);
    }
    return pixels;
}

/// Writes @p pixels, row by row, into the box x0..x1 by y0..y1 of @p image.
void paste_pixels(terrain_image& image, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1, const std::vector<float>& pixels)
{
    const size_t width = x1 - x0 + 1;
    for(uint32_t y = y0; y <= y1; ++y)
    {
        std::copy_n(pixels.begin() + std::ptrdiff_t(size_t(y - y0) * width), width, image.values.begin() + std::ptrdiff_t(size_t(y) * image.width + x0));
    }
}
} // namespace

void terrain_brush_service::pixel_box::add(uint32_t from_x, uint32_t from_y, uint32_t to_x, uint32_t to_y)
{
    if(is_empty)
    {
        x0 = from_x;
        y0 = from_y;
        x1 = to_x;
        y1 = to_y;
        is_empty = false;
        return;
    }
    x0 = std::min(x0, from_x);
    y0 = std::min(y0, from_y);
    x1 = std::max(x1, to_x);
    y1 = std::max(y1, to_y);
}

auto save_terrain_brush_image(const fs::path& path, const terrain_image& image, bool is_heights) -> bool
{
    fs::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    // Written beside it and moved over it: a failed write leaves the old file whole.
    bool is_written = false;
    asset_writer::atomic_write_file(path,
                                    [&](const fs::path& temp)
                                    {
                                        is_written = write_brush_image_file(temp, image, is_heights);
                                        if(!is_written)
                                        {
                                            fs::error_code remove_ec;
                                            fs::remove(temp, remove_ec);
                                        }
                                    },
                                    ec);
    if(ec || !is_written)
    {
        APPLOG_ERROR("The terrain layer image {} could not be written.", path.generic_string());
        return false;
    }
    return true;
}

auto export_terrain_heights(const terrain_data& data, const fs::path& path) -> bool
{
    const terrain_layout& layout = data.layout;
    terrain_image heights;
    heights.width = layout.get_samples_x();
    heights.height = layout.get_samples_z();
    heights.values.resize(size_t(heights.width) * heights.height);
    // The image's top row is the terrain's far edge (greatest z), as the Heightmap modifier reads one.
    for(uint32_t z = 0; z < heights.height; ++z)
    {
        for(uint32_t x = 0; x < heights.width; ++x)
        {
            heights.values[size_t(heights.height - 1 - z) * heights.width + x] = layout.decode_height(data.get_sample(x, z));
        }
    }
    return save_terrain_brush_image(path, heights, true);
}

auto terrain_brush_service::init(rtti::context& ctx) -> bool
{
    (void)ctx;
    return true;
}

auto terrain_brush_service::deinit(rtti::context& ctx) -> bool
{
    (void)ctx;
    images_.clear();
    return true;
}

auto terrain_brush_service::get_sculpt_key(const std::string& terrain_id) -> std::string
{
    return std::string(BRUSH_IMAGE_FOLDER) + terrain_id + " Sculpt.exr";
}

auto terrain_brush_service::get_paint_key(const std::string& terrain_id, uint32_t layer) -> std::string
{
    return std::string(BRUSH_IMAGE_FOLDER) + terrain_id + " Paint " + std::to_string(layer) + ".png";
}

auto terrain_brush_service::get_hole_key(const std::string& terrain_id) -> std::string
{
    return std::string(BRUSH_IMAGE_FOLDER) + terrain_id + " Holes.png";
}

auto terrain_brush_service::is_ready_for_stroke(rtti::context& ctx) const -> bool
{
    // The brushes edit the scene's files: never while playing.
    if(ctx.has<play_mode>() && ctx.get_cached<play_mode>().is_active())
    {
        return false;
    }
    const auto& bakes = ctx.get_cached<terrain_bake_service>();
    return !bakes.is_busy() && bakes.get_check_count() > pinned_check_;
}

auto terrain_brush_service::get_ramp_start() const -> hpp::optional<math::vec3>
{
    if(!in_stroke_ || settings.mode != terrain_brush_mode::ramp)
    {
        return hpp::nullopt;
    }
    return ramp_origin_ + ramp_start_;
}

auto terrain_brush_service::get_image(entt::handle terrain, const std::string& key, bool is_heights) -> edit_image*
{
    const terrain_layout& layout = terrain.get<terrain_component>().get_layout();
    const uint32_t width = layout.get_samples_x();
    const uint32_t height = layout.get_samples_z();
    const fs::path path = fs::resolve_protocol(key);
    auto found = images_.find(key);
    // A key resolves to another file in another project.
    const bool fits = found != images_.end() && found->second.image && found->second.image->width == width &&
                      found->second.image->height == height && found->second.path == path;
    if(fits)
    {
        return &found->second;
    }
    const std::string refused_key = key + "@" + std::to_string(width) + "x" + std::to_string(height);
    if(refused_.count(refused_key) != 0)
    {
        return nullptr;
    }
    const auto read = load_terrain_image(path);
    if(read && (read->width != width || read->height != height))
    {
        // Painted for another layout: the brush never overwrites it.
        is_refused(refused_key,
                   fmt::format("The terrain brush image {} is {} by {} pixels and the terrain now has {} by {} samples, "
                               "so the brush leaves it alone. Remove its modifier, or bring the layout back, to brush "
                               "there again.",
                               key,
                               read->width,
                               read->height,
                               width,
                               height));
        return nullptr;
    }
    auto& image = images_[key];
    image.key = key;
    image.path = path;
    image.is_heights = is_heights;
    image.is_holes = key.size() >= 10 && key.compare(key.size() - 10, 10, " Holes.png") == 0;
    image.image = std::make_shared<terrain_image>();
    if(read)
    {
        *image.image = *read;
    }
    else
    {
        // Nothing raised, painted or cut yet.
        image.image->width = width;
        image.image->height = height;
        image.image->values.assign(size_t(width) * height, 0.0f);
        save_terrain_brush_image(image.path, *image.image, is_heights);
    }
    image.image->key = compute_terrain_image_key(*image.image);
    return &image;
}

auto terrain_brush_service::is_refused(const std::string& key, const std::string& reason) -> bool
{
    if(refused_.insert(key).second)
    {
        APPLOG_WARNING("{}", reason);
    }
    return true;
}

template<typename Modifier, typename ImageOf>
auto terrain_brush_service::find_brush_layer(rtti::context& ctx, entt::handle terrain, const std::string& key, ImageOf image_of)
    -> Modifier*
{
    auto& registry = *terrain.registry();
    for(const auto entity : registry.view<Modifier>())
    {
        // The modifiers that shape this terrain, as its bake gathers them.
        if(find_modifier_terrain(registry, entity) != terrain.entity())
        {
            continue;
        }
        auto* modifier = &registry.get<Modifier>(entity);
        auto& image = image_of(*modifier);
        const std::string current = image.id();
        if(current == key)
        {
            return modifier;
        }
        if(is_other_terrains_brush_image(current, key))
        {
            // A duplicated terrain's layer still reads the original's file: it takes a copy as its own first, so
            // brushing one terrain never changes the other.
            const fs::path own = fs::resolve_protocol(key);
            fs::error_code ec;
            if(!fs::exists(own, ec))
            {
                const fs::path source = fs::resolve_protocol(current);
                asset_writer::atomic_write_file(own,
                                                [&](const fs::path& temp)
                                                {
                                                    fs::error_code copy_ec;
                                                    fs::copy_file(source, temp, fs::copy_options::overwrite_existing, copy_ec);
                                                },
                                                ec);
            }
            image = get_brush_image_asset(ctx, key);
            return modifier;
        }
    }
    return nullptr;
}

auto terrain_brush_service::fits_layout(const math::vec2& size, entt::handle terrain, const std::string& key) -> bool
{
    const math::vec2 terrain_size = terrain.get<terrain_component>().get_layout().get_size();
    if(std::abs(size.x - terrain_size.x) < 0.01f && std::abs(size.y - terrain_size.y) < 0.01f)
    {
        return true;
    }
    is_refused(key,
               fmt::format("The terrain brush layer {} covers {} by {} metres and the terrain now covers {} by {}, so the "
                           "brush leaves it alone. Remove its modifier, or bring the layout back, to brush there again.",
                           key,
                           size.x,
                           size.y,
                           terrain_size.x,
                           terrain_size.y));
    return false;
}

auto terrain_brush_service::get_sculpt_image(rtti::context& ctx, entt::handle terrain) -> edit_image*
{
    const std::string id = get_entity_id_text(terrain);
    if(id.empty())
    {
        return nullptr;
    }
    const std::string key = get_sculpt_key(id);
    auto* heightmap = find_brush_layer<terrain_heightmap_component>(ctx,
                                                                    terrain,
                                                                    key,
                                                                    [](terrain_heightmap_component& modifier) -> asset_handle<gfx::texture>&
                                                                    {
                                                                        return modifier.heightmap;
                                                                    });
    if(heightmap != nullptr && !fits_layout(heightmap->size, terrain, key))
    {
        return nullptr;
    }
    auto* image = get_image(terrain, key, true);
    if(image == nullptr || heightmap != nullptr)
    {
        return image;
    }
    const auto& component = terrain.get<terrain_component>();
    auto layer = scene::create_entity(*terrain.registry(), "Sculpt Layer", terrain);
    layer.get<transform_component>().set_position_global(get_terrain_centre(component.get_layout(), component.get_origin()));
    auto& created = layer.emplace<terrain_heightmap_component>();
    created.heightmap = get_brush_image_asset(ctx, key);
    created.size = component.get_layout().get_size();
    created.height_offset = 0.0f;
    created.height_scale = 1.0f;
    created.blend = terrain_height_blend::add;
    created.modifier.order = SCULPT_LAYER_ORDER;
    return image;
}

auto terrain_brush_service::get_paint_image(rtti::context& ctx, entt::handle terrain, uint32_t layer) -> edit_image*
{
    const std::string id = get_entity_id_text(terrain);
    const auto& component = terrain.get<terrain_component>();
    if(id.empty() || layer >= component.get_layers().size())
    {
        return nullptr;
    }
    const std::string key = get_paint_key(id, layer);
    auto* paint = find_brush_layer<terrain_paint_component>(ctx,
                                                            terrain,
                                                            key,
                                                            [](terrain_paint_component& modifier) -> asset_handle<gfx::texture>&
                                                            {
                                                                return modifier.weight_map;
                                                            });
    if(paint != nullptr && !fits_layout(paint->size, terrain, key))
    {
        return nullptr;
    }
    auto* image = get_image(terrain, key, false);
    if(image == nullptr || paint != nullptr)
    {
        return image;
    }
    const auto& layers = component.get_layers();
    const std::string name = !layers[layer].name.empty() ? layers[layer].name : std::to_string(layer);
    auto entity = scene::create_entity(*terrain.registry(), "Paint " + name, terrain);
    entity.get<transform_component>().set_position_global(get_terrain_centre(component.get_layout(), component.get_origin()));
    auto& created = entity.emplace<terrain_paint_component>();
    created.weight_map = get_brush_image_asset(ctx, key);
    created.layer = layer;
    created.size = component.get_layout().get_size();
    created.strength = 1.0f;
    created.falloff = 0.0f;
    created.modifier.order = PAINT_LAYER_ORDER + float(layer);
    return image;
}

auto terrain_brush_service::get_hole_image(rtti::context& ctx, entt::handle terrain) -> edit_image*
{
    const std::string id = get_entity_id_text(terrain);
    if(id.empty())
    {
        return nullptr;
    }
    const std::string key = get_hole_key(id);
    auto* hole = find_brush_layer<terrain_hole_component>(ctx,
                                                          terrain,
                                                          key,
                                                          [](terrain_hole_component& modifier) -> asset_handle<gfx::texture>&
                                                          {
                                                              return modifier.mask;
                                                          });
    if(hole != nullptr && !fits_layout(hole->size, terrain, key))
    {
        return nullptr;
    }
    auto* image = get_image(terrain, key, false);
    if(image == nullptr || hole != nullptr)
    {
        return image;
    }
    const auto& component = terrain.get<terrain_component>();
    auto entity = scene::create_entity(*terrain.registry(), "Hole Layer", terrain);
    entity.get<transform_component>().set_position_global(get_terrain_centre(component.get_layout(), component.get_origin()));
    auto& created = entity.emplace<terrain_hole_component>();
    created.mask = get_brush_image_asset(ctx, key);
    created.size = component.get_layout().get_size();
    created.modifier.order = HOLE_LAYER_ORDER;
    return image;
}

auto terrain_brush_service::get_target_image(rtti::context& ctx, entt::handle terrain, const terrain_brush_settings& brush)
    -> edit_image*
{
    switch(brush.mode)
    {
        case terrain_brush_mode::paint:
            return get_paint_image(ctx, terrain, brush.layer);
        case terrain_brush_mode::hole:
            return get_hole_image(ctx, terrain);
        default:
            return get_sculpt_image(ctx, terrain);
    }
}

auto terrain_brush_service::get_other_paint_images(entt::handle terrain, const terrain_brush_settings& brush)
    -> std::vector<edit_image*>
{
    std::vector<edit_image*> others;
    if(brush.mode != terrain_brush_mode::paint || brush.invert)
    {
        return others;
    }
    // The terrain's own Paint layers of the brushes.
    const std::string id = get_entity_id_text(terrain);
    auto& registry = *terrain.registry();
    for(const auto entity : registry.view<terrain_paint_component>())
    {
        const auto* paint = &registry.get<terrain_paint_component>(entity);
        if(paint->layer == brush.layer || find_modifier_terrain(registry, entity) != terrain.entity())
        {
            continue;
        }
        const std::string key = get_paint_key(id, paint->layer);
        if(paint->weight_map.id() != key)
        {
            continue;
        }
        auto* image = get_image(terrain, key, false);
        if(image != nullptr && std::find(others.begin(), others.end(), image) == others.end())
        {
            others.push_back(image);
        }
    }
    return others;
}

void terrain_brush_service::pin(rtti::context& ctx, edit_image& image, bool now)
{
    const auto time = std::chrono::steady_clock::now();
    if(!now && time - image.pinned < PIN_INTERVAL)
    {
        return;
    }
    image.pinned = time;
    auto& bakes = ctx.get_cached<terrain_bake_service>();
    bakes.get_image_cache()->pin(image.path, make_snapshot(*image.image));
    bakes.request_check();
    pinned_check_ = bakes.get_check_count();
}

void terrain_brush_service::apply_ramp(edit_image& target,
                                       const terrain_brush_settings& brush,
                                       const math::vec3& origin,
                                       const math::vec3& point)
{
    auto& values = target.image->values;
    const auto& before = target.before->values;
    const uint32_t width = target.image->width;
    const uint32_t height = target.image->height;
    const terrain_layout& layout = stroke_data_->layout;
    const float spacing = layout.sample_spacing;
    // The ramp laid last goes, so the one laid now works on the ground as the stroke found it.
    if(!ramp_box_.is_empty)
    {
        paste_pixels(*target.image, ramp_box_.x0, ramp_box_.y0, ramp_box_.x1, ramp_box_.y1,
                     copy_pixels(*target.before, ramp_box_.x0, ramp_box_.y0, ramp_box_.x1, ramp_box_.y1));
    }
    const math::vec2 start(ramp_start_.x / spacing, ramp_start_.z / spacing);
    const math::vec2 local(point.x - origin.x, point.z - origin.z);
    const math::vec2 end = local / spacing;
    const float radius = std::max(brush.radius / spacing, 0.5f);
    const auto range = get_sample_range(start, end, radius, width, height);
    const auto ground_before = [&](uint32_t x, uint32_t z)
    {
        return layout.decode_height(stroke_data_->get_sample(x, z));
    };
    const float end_height = stroke_data_->sample_height(local).value_or(ramp_start_.y);
    ramp_box_ = {};
    for(uint32_t z = range.z0; z <= range.z1; ++z)
    {
        for(uint32_t x = range.x0; x <= range.x1; ++x)
        {
            float along = 0.0f;
            const float d = get_segment_distance(math::vec2(float(x), float(z)), start, end, along) / radius;
            const float falloff = get_brush_falloff(d, brush.hardness);
            if(falloff <= 0.0f)
            {
                continue;
            }
            const size_t index = size_t(height - 1 - z) * width + x;
            const float target_height = ramp_start_.y + (end_height - ramp_start_.y) * along;
            values[index] = before[index] + (target_height - ground_before(x, z)) * falloff;
            ramp_box_.add(x, height - 1 - z, x, height - 1 - z);
        }
    }
    if(!ramp_box_.is_empty)
    {
        target.changed.add(ramp_box_.x0, ramp_box_.y0, ramp_box_.x1, ramp_box_.y1);
        target.is_changed = true;
    }
}

auto terrain_brush_service::apply(rtti::context& ctx,
                                  entt::handle terrain,
                                  const terrain_brush_settings& brush,
                                  const math::vec3& point,
                                  float seconds) -> bool
{
    const auto* component = terrain ? terrain.try_get<terrain_component>() : nullptr;
    if(component == nullptr || !component->get_data())
    {
        return false;
    }
    const auto data = component->get_data();
    const terrain_layout& layout = data->layout;
    if(layout != component->get_layout())
    {
        // The layout changed and is not baked yet: the images would not line up with it.
        return false;
    }
    const math::vec3 origin = component->get_origin();
    const math::vec2 local(point.x - origin.x, point.z - origin.z);
    const math::vec2 size = layout.get_size();
    if(local.x < -brush.radius || local.y < -brush.radius || local.x > size.x + brush.radius || local.y > size.y + brush.radius)
    {
        return false;
    }
    // A stroke starts from the ground as the last stroke left it: once the bakes have it.
    if(!in_stroke_ && !is_ready_for_stroke(ctx))
    {
        return false;
    }
    edit_image* target = get_target_image(ctx, terrain, brush);
    if(target == nullptr)
    {
        return false;
    }
    const std::vector<edit_image*> others = get_other_paint_images(terrain, brush);
    if(!in_stroke_)
    {
        in_stroke_ = true;
        flatten_height_ = data->sample_height(local).value_or(0.0f);
        stroke_data_ = data;
        ramp_start_ = math::vec3(local.x, flatten_height_, local.y);
        ramp_origin_ = origin;
        ramp_box_ = {};
    }
    for(auto* image : others)
    {
        if(!image->before)
        {
            image->before = make_snapshot(*image->image);
        }
    }
    if(!target->before)
    {
        target->before = make_snapshot(*target->image);
    }
    if(brush.mode == terrain_brush_mode::ramp)
    {
        apply_ramp(*target, brush, origin, point);
        if(target->is_changed)
        {
            pin(ctx, *target, false);
        }
        return true;
    }

    auto& values = target->image->values;
    const uint32_t width = target->image->width;
    const uint32_t height = target->image->height;
    const float spacing = layout.sample_spacing;
    const float radius = std::max(brush.radius / spacing, 0.5f);
    const math::vec2 centre = local / spacing;
    // The erode brush moves ground between neighbours: its range reaches one sample past the brush.
    const float reach = brush.mode == terrain_brush_mode::erode ? radius + 1.0f : radius;
    const auto range = get_sample_range(centre, centre, reach, width, height);
    const float rate = std::clamp(brush.strength, 0.0f, 1.0f) * std::max(seconds, 0.0f);
    const float direction = brush.invert ? -1.0f : 1.0f;
    // The height of sample (x, z) now: the stroke's first bake with the sculpt layer's change since applied.
    const auto& before = target->before->values;
    const auto height_now = [&](uint32_t x, uint32_t z)
    {
        const size_t index = size_t(height - 1 - z) * width + x;
        return layout.decode_height(stroke_data_->get_sample(x, z)) - before[index] + values[index];
    };
    const auto falloff_at = [&](uint32_t x, uint32_t z)
    {
        return get_brush_falloff(math::length(math::vec2(float(x), float(z)) - centre) / radius, brush.hardness);
    };
    const size_t range_width = range.x1 - range.x0 + 1;
    const auto range_index = [&](uint32_t x, uint32_t z)
    {
        return size_t(z - range.z0) * range_width + (x - range.x0);
    };

    // What the brush moves each sample toward, worked out before the dab changes anything.
    std::vector<float> moved;
    if(brush.mode == terrain_brush_mode::smooth)
    {
        // The neighbourhood's mean, from the heights before this dab, so the dab reads none of its own changes.
        moved.resize(range_width * (range.z1 - range.z0 + 1));
        for(uint32_t z = range.z0; z <= range.z1; ++z)
        {
            for(uint32_t x = range.x0; x <= range.x1; ++x)
            {
                float sum = 0.0f;
                int count = 0;
                for(int dz = -2; dz <= 2; ++dz)
                {
                    for(int dx = -2; dx <= 2; ++dx)
                    {
                        const int sx = std::clamp(int(x) + dx, 0, int(width) - 1);
                        const int sz = std::clamp(int(z) + dz, 0, int(height) - 1);
                        sum += height_now(uint32_t(sx), uint32_t(sz));
                        ++count;
                    }
                }
                moved[range_index(x, z)] = sum / float(count);
            }
        }
    }
    else if(brush.mode == terrain_brush_mode::erode)
    {
        // Thermal erosion: each pass, ground steeper than the talus slope slides half its excess to the lower
        // neighbour, as much as the brush lets it move there. The heights after the passes are the targets.
        moved.resize(range_width * (range.z1 - range.z0 + 1));
        for(uint32_t z = range.z0; z <= range.z1; ++z)
        {
            for(uint32_t x = range.x0; x <= range.x1; ++x)
            {
                moved[range_index(x, z)] = height_now(x, z);
            }
        }
        const float talus = std::tan(math::radians(std::clamp(brush.talus_angle, 1.0f, 89.0f))) * spacing;
        const float share = std::min(rate * ERODE_SPEED, 0.5f);
        std::vector<float> change(moved.size());
        for(int pass = 0; pass < ERODE_PASSES; ++pass)
        {
            std::fill(change.begin(), change.end(), 0.0f);
            for(uint32_t z = range.z0; z <= range.z1; ++z)
            {
                for(uint32_t x = range.x0; x <= range.x1; ++x)
                {
                    const float work = falloff_at(x, z);
                    if(work <= 0.0f)
                    {
                        continue;
                    }
                    const float here = moved[range_index(x, z)];
                    const int neighbours[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
                    for(const auto& offset : neighbours)
                    {
                        const int nx = int(x) + offset[0];
                        const int nz = int(z) + offset[1];
                        if(nx < int(range.x0) || nx > int(range.x1) || nz < int(range.z0) || nz > int(range.z1))
                        {
                            continue;
                        }
                        const float excess = here - moved[range_index(uint32_t(nx), uint32_t(nz))] - talus;
                        if(excess > 0.0f)
                        {
                            const float slide = excess * 0.5f * share * work * 0.25f;
                            change[range_index(x, z)] -= slide;
                            change[range_index(uint32_t(nx), uint32_t(nz))] += slide;
                        }
                    }
                }
            }
            for(size_t i = 0; i < moved.size(); ++i)
            {
                moved[i] += change[i];
            }
        }
    }

    bool is_changed = false;
    std::vector<char> others_changed(others.size(), 0);
    for(uint32_t z = range.z0; z <= range.z1; ++z)
    {
        for(uint32_t x = range.x0; x <= range.x1; ++x)
        {
            const float falloff = falloff_at(x, z);
            const bool moves_beyond = brush.mode == terrain_brush_mode::erode;
            if(falloff <= 0.0f && !moves_beyond)
            {
                continue;
            }
            const size_t index = size_t(height - 1 - z) * width + x;
            const float share = std::min(rate * falloff * BLEND_SPEED, 1.0f);
            float& value = values[index];
            const float old_value = value;
            switch(brush.mode)
            {
                case terrain_brush_mode::raise:
                    value += direction * rate * falloff * SCULPT_SPEED;
                    break;
                case terrain_brush_mode::lower:
                    value -= direction * rate * falloff * SCULPT_SPEED;
                    break;
                case terrain_brush_mode::smooth:
                    value += (moved[range_index(x, z)] - height_now(x, z)) * share;
                    break;
                case terrain_brush_mode::flatten:
                {
                    const float now = height_now(x, z);
                    const float step = brush.terrace_step;
                    // A terrace settled at its height reads back as much as a stored step below it.
                    const float goal = step > 0.0f ? std::floor((now + layout.get_height_step()) / step) * step : flatten_height_;
                    value += (goal - now) * share;
                    break;
                }
                case terrain_brush_mode::erode:
                    value += moved[range_index(x, z)] - height_now(x, z);
                    break;
                case terrain_brush_mode::noise:
                {
                    terrain_noise_settings noise;
                    noise.wavelength = std::max(brush.noise_size, 0.1f);
                    noise.octaves = 4;
                    const float bump = terrain_noise_op::sample(noise, math::vec2(float(x), float(z)) * spacing);
                    value += direction * bump * rate * falloff * SCULPT_SPEED * 0.5f;
                    break;
                }
                case terrain_brush_mode::hole:
                    value += ((brush.invert ? 0.0f : 1.0f) - value) * share;
                    break;
                case terrain_brush_mode::paint:
                    if(brush.invert)
                    {
                        value -= value * share;
                        break;
                    }
                    value += (1.0f - value) * share;
                    for(size_t o = 0; o < others.size(); ++o)
                    {
                        float& weight = others[o]->image->values[index];
                        if(weight > 0.0f && share > 0.0f)
                        {
                            weight *= 1.0f - share;
                            others_changed[o] = 1;
                        }
                    }
                    break;
                case terrain_brush_mode::ramp:
                    break;
            }
            is_changed = is_changed || value != old_value;
        }
    }
    const uint32_t top = height - 1 - range.z1;
    const uint32_t bottom = height - 1 - range.z0;
    if(is_changed)
    {
        target->is_changed = true;
        target->changed.add(range.x0, top, range.x1, bottom);
        pin(ctx, *target, false);
    }
    for(size_t o = 0; o < others.size(); ++o)
    {
        if(others_changed[o] != 0)
        {
            others[o]->is_changed = true;
            others[o]->changed.add(range.x0, top, range.x1, bottom);
            pin(ctx, *others[o], false);
        }
    }
    return true;
}

void terrain_brush_service::end_stroke(rtti::context& ctx)
{
    if(!in_stroke_)
    {
        return;
    }
    in_stroke_ = false;
    stroke_data_.reset();
    ramp_box_ = {};
    // One image's change: its pixels in the box the stroke changed, before and after, and the image's size. The rest of
    // the image is the same on both sides, so the undo step keeps no more.
    struct change
    {
        std::string key;
        fs::path path;
        bool is_heights = false;
        uint32_t width = 0;
        uint32_t height = 0;
        pixel_box box;
        std::vector<float> before;
        std::vector<float> after;
    };
    auto changes = std::make_shared<std::vector<change>>();
    const char* name = "Terrain Sculpt";
    for(auto& [key, image] : images_)
    {
        if(image.is_changed && image.before && !image.changed.is_empty)
        {
            const auto& box = image.changed;
            changes->push_back({key,
                                image.path,
                                image.is_heights,
                                image.image->width,
                                image.image->height,
                                box,
                                copy_pixels(*image.before, box.x0, box.y0, box.x1, box.y1),
                                copy_pixels(*image.image, box.x0, box.y0, box.x1, box.y1)});
            name = image.is_holes ? "Terrain Holes" : !image.is_heights ? "Terrain Paint" : name;
        }
        image.is_changed = false;
        image.changed = {};
        image.before.reset();
    }
    if(changes->empty())
    {
        return;
    }
    // Puts each image's box back to its values before or after the stroke: in the image the brushes change, its file,
    // and what the bake reads.
    const auto set_images = [this, changes = std::shared_ptr<const std::vector<change>>(changes)](bool use_after)
    {
        auto& context = engine::context();
        auto& bakes = context.get_cached<terrain_bake_service>();
        auto& cache = *bakes.get_image_cache();
        for(const auto& change : *changes)
        {
            auto found = images_.find(change.key);
            std::shared_ptr<terrain_image> image;
            if(found != images_.end() && found->second.image)
            {
                image = found->second.image;
            }
            else if(auto read = load_terrain_image(change.path))
            {
                image = std::make_shared<terrain_image>(*read);
            }
            if(!image || image->width != change.width || image->height != change.height)
            {
                APPLOG_WARNING("The terrain layer image {} changed size since the stroke, so its undo step was left out.",
                               change.key);
                continue;
            }
            const auto& box = change.box;
            paste_pixels(*image, box.x0, box.y0, box.x1, box.y1, use_after ? change.after : change.before);
            save_terrain_brush_image(change.path, *image, change.is_heights);
            // The values as the file gives them (a PNG keeps 256 steps): what a deploy reads and bakes too. An EXR keeps
            // them exactly.
            const auto written = change.is_heights ? nullptr : load_terrain_image(change.path);
            const auto kept = written ? written : make_snapshot(*image);
            cache.pin(change.path, kept);
            *image = *kept;
        }
        bakes.request_check();
        pinned_check_ = bakes.get_check_count();
    };
    // The Scene view strokes outside any action: the step is recorded for undo here.
    auto& em = ctx.get_cached<editing_manager>();
    editing_manager::undo_scope scope(&em);
    em.do_action(
        name,
        [set_images]()
        {
            set_images(true);
        },
        [set_images]()
        {
            set_images(false);
        });
}

} // namespace unravel
