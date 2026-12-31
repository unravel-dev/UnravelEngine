#include "foliage_impostor_baker.h"

#include <asset_compiler/generated_asset.h>
#include <editor/assets/asset_actions.h>
#include <editor/editing/editing_manager.h>
#include <engine/assets/asset_manager.h>
#include <engine/assets/impl/asset_writer.h>
#include <engine/assets/impl/asset_extensions.h>
#include <engine/ecs/scene.h>
#include <engine/events.h>
#include <engine/foliage/ecs/components/foliage_component.h>
#include <engine/foliage/foliage_impostor.h>
#include <engine/meta/assets/asset_database.hpp>
#include <engine/meta/foliage/foliage_type.hpp>
#include <engine/play_mode.h>
#include <engine/rendering/material.h>
#include <engine/rendering/material_graph/graph_material.h>
#include <engine/rendering/mesh.h>
#include <engine/rendering/model.h>
#include <engine/rendering/pipeline/deferred/pipeline.h>
#include <engine/threading/threader.h>

#include <bimg/bimg.h>
#include <bx/file.h>
#include <logging/logging.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <fstream>
#include <set>

namespace unravel
{

namespace
{
/// How long a queued type may wait for its assets and the GPU programs before its bake is given up, however fast the
/// editor draws.
constexpr std::chrono::seconds IMPOSTOR_MAX_WAIT{60};
/// Seconds between the looks for the open scene's Foliage Types whose impostors are out of date.
constexpr double FOLIAGE_STALE_IMPOSTOR_CHECK_SECONDS = 2.0;
/// How long a type whose automatic bake did not finish waits before it is queued again.
constexpr std::chrono::minutes FOLIAGE_STALE_IMPOSTOR_RETRY{5};
/// Texels the dilation reaches past the plant: enough for the mips a far impostor reads.
constexpr uint32_t IMPOSTOR_DILATION_PASSES = 16;

/// The texture import settings of an atlas: the colour in sRGB keeping its alpha's coverage, the others linear.
auto make_atlas_importer(bool is_color) -> std::shared_ptr<texture_importer_meta>
{
    auto importer = std::make_shared<texture_importer_meta>();
    importer->colorspace = is_color ? texture_importer_meta::color_space::srgb : texture_importer_meta::color_space::linear;
    importer->generate_mipmaps = true;
    importer->keep_alpha_coverage = is_color;
    importer->alpha_cutoff = 0.5f;
    return importer;
}

/// @p pixels (RGBA8, @p size x @p size, the top row first) as a PNG file's bytes.
auto encode_png(const std::vector<uint8_t>& pixels, uint32_t size) -> std::vector<uint8_t>
{
    bx::DefaultAllocator allocator;
    bx::MemoryBlock block(&allocator);
    bx::MemoryWriter writer(&block);
    bx::Error err;
    bimg::imageWritePng(&writer, size, size, size * 4, pixels.data(), bimg::TextureFormat::RGBA8, false, &err);
    if(!err.isOk())
    {
        return {};
    }
    const auto* data = static_cast<const uint8_t*>(block.more(0));
    return std::vector<uint8_t>(data, data + writer.seek(0, bx::Whence::Current));
}

/// The atlas files of @p type: beside it, named after it.
auto get_atlas_path(const asset_handle<foliage_type>& type, const char* atlas) -> fs::path
{
    const fs::path type_path = fs::absolute(fs::resolve_protocol(type.id()));
    return type_path.parent_path() / (type_path.stem().string() + " Impostor " + atlas + ".png");
}

/// A written atlas: its texture, and whether it now holds the bake (written, unchanged or replaced) rather than an
/// edit the bake kept.
struct written_atlas
{
    asset_handle<gfx::texture> texture;
    bool holds_bake = false;
};

/// Writes @p png as the generated texture at @p path, a by-product of @p source_uid, with @p importer as its import
/// settings when its .meta has none yet. The texture is empty when it could not be written.
auto write_atlas(asset_manager& am,
                 const fs::path& path,
                 const hpp::uuid& source_uid,
                 const std::vector<uint8_t>& png,
                 const std::shared_ptr<texture_importer_meta>& importer) -> written_atlas
{
    const auto uid = am.add_asset_for_path(path, false);
    const fs::path meta_path = path.string() + ex::get_meta_format();
    asset_meta meta;
    if(!load_from_file(meta_path.string(), meta) || !meta.importer)
    {
        meta.uid = uid;
        meta.type = path.extension().string();
        meta.importer = importer;
        save_to_file(meta_path.string(), meta);
    }
    const auto result = generated_asset::write_file(am,
                                                    path,
                                                    uid,
                                                    source_uid,
                                                    [&png](const fs::path& temp)
                                                    {
                                                        std::ofstream stream(temp, std::ios::binary | std::ios::trunc);
                                                        stream.write(reinterpret_cast<const char*>(png.data()), std::streamsize(png.size()));
                                                    });
    if(result == generated_asset::write_result::failed)
    {
        return {};
    }
    const bool is_kept = result == generated_asset::write_result::kept_edited;
    if(is_kept)
    {
        APPLOG_WARNING("{} was edited since its last bake, so the bake kept it and the impostor stays out of date. Delete it to "
                       "take the new bake.",
                       path.string());
    }
    return {am.get_asset<gfx::texture>(fs::convert_to_protocol(path).generic_string()), !is_kept};
}

/// The material each slot of @p mesh draws for @p type (get_foliage_slot_material); null for a slot whose material
/// still loads.
auto get_slot_materials(const foliage_type& type, const mesh& mesh_ref) -> std::vector<std::shared_ptr<material>>
{
    const auto imported = mesh_ref.get_imported_materials();
    std::vector<std::shared_ptr<material>> materials(mesh_ref.get_data_groups_count());
    for(size_t slot = 0; slot < materials.size(); ++slot)
    {
        auto mat = get_foliage_slot_material(type, imported, slot).try_get();
        materials[slot] = mat && !asset_handle<material>::is_empty(mat) ? mat : nullptr;
    }
    return materials;
}
} // namespace

void dilate_foliage_impostor_atlases(std::vector<uint8_t>& color,
                                     std::vector<uint8_t>& normal,
                                     std::vector<uint8_t>& subsurface,
                                     uint32_t size,
                                     uint32_t frames,
                                     uint32_t passes)
{
    const size_t texels = size_t(size) * size;
    if(frames == 0 || color.size() < texels * 4 || normal.size() < texels * 4 || subsurface.size() < texels * 4)
    {
        return;
    }
    const uint32_t frame_size = size / frames;
    std::vector<uint8_t> filled(texels);
    for(size_t i = 0; i < texels; ++i)
    {
        filled[i] = color[i * 4 + 3] > 0 ? 1 : 0;
    }
    struct fill
    {
        size_t texel = 0;
        std::array<uint8_t, 11> values{};
    };
    std::vector<fill> fresh;
    for(uint32_t pass = 0; pass < passes; ++pass)
    {
        fresh.clear();
        for(uint32_t y = 0; y < size; ++y)
        {
            for(uint32_t x = 0; x < size; ++x)
            {
                const size_t texel = size_t(y) * size + x;
                if(filled[texel] != 0)
                {
                    continue;
                }
                // The filled neighbours in the same frame: a frame never takes another frame's texels.
                const uint32_t frame_x = x / frame_size;
                const uint32_t frame_y = y / frame_size;
                std::array<uint32_t, 11> sum{};
                uint32_t count = 0;
                for(int dy = -1; dy <= 1; ++dy)
                {
                    for(int dx = -1; dx <= 1; ++dx)
                    {
                        const int nx = int(x) + dx;
                        const int ny = int(y) + dy;
                        const bool is_inside = nx >= 0 && ny >= 0 && nx < int(size) && ny < int(size) &&
                                               uint32_t(nx) / frame_size == frame_x && uint32_t(ny) / frame_size == frame_y;
                        const size_t neighbour = is_inside ? size_t(ny) * size + size_t(nx) : 0;
                        if(!is_inside || filled[neighbour] == 0)
                        {
                            continue;
                        }
                        for(int c = 0; c < 3; ++c)
                        {
                            sum[size_t(c)] += color[neighbour * 4 + size_t(c)];
                        }
                        for(int c = 0; c < 4; ++c)
                        {
                            sum[3 + size_t(c)] += normal[neighbour * 4 + size_t(c)];
                            sum[7 + size_t(c)] += subsurface[neighbour * 4 + size_t(c)];
                        }
                        ++count;
                    }
                }
                if(count == 0)
                {
                    continue;
                }
                fill item;
                item.texel = texel;
                for(size_t v = 0; v < sum.size(); ++v)
                {
                    item.values[v] = uint8_t((sum[v] + count / 2) / count);
                }
                fresh.push_back(item);
            }
        }
        if(fresh.empty())
        {
            break;
        }
        for(const auto& item : fresh)
        {
            for(size_t c = 0; c < 3; ++c)
            {
                color[item.texel * 4 + c] = item.values[c];
            }
            for(size_t c = 0; c < 4; ++c)
            {
                normal[item.texel * 4 + c] = item.values[3 + c];
                subsurface[item.texel * 4 + c] = item.values[7 + c];
            }
            filled[item.texel] = 1;
        }
    }
}

foliage_impostor_baker::foliage_impostor_baker() = default;
foliage_impostor_baker::~foliage_impostor_baker() = default;

auto foliage_impostor_baker::init(rtti::context& ctx) -> bool
{
    auto& ev = ctx.get_cached<events>();
    ev.on_frame_update.connect(sentinel_, this, &foliage_impostor_baker::on_frame_update);
    // The GPU work goes in with the frame's other drawing, after the views and before the editor's UI.
    ev.on_frame_render.connect(sentinel_, -50000, this, &foliage_impostor_baker::on_frame_render);
    return true;
}

auto foliage_impostor_baker::deinit(rtti::context& /*ctx*/) -> bool
{
    queue_.clear();
    running_ = {};
    pipeline_.reset();
    return true;
}

void foliage_impostor_baker::request(const asset_handle<foliage_type>& type)
{
    const bool is_known = running_.uid() == type.uid() ||
                          std::any_of(queue_.begin(),
                                      queue_.end(),
                                      [&type](const asset_handle<foliage_type>& queued)
                                      {
                                          return queued.uid() == type.uid();
                                      });
    if(type && !is_known)
    {
        queue_.push_back(type);
    }
}

auto foliage_impostor_baker::is_busy() const -> bool
{
    return static_cast<bool>(running_) || !queue_.empty();
}

auto foliage_impostor_baker::get_pending() const -> std::vector<std::string>
{
    std::vector<std::string> keys;
    if(running_)
    {
        keys.push_back(running_.id());
    }
    for(const auto& queued : queue_)
    {
        keys.push_back(queued.id());
    }
    return keys;
}

void foliage_impostor_baker::on_frame_update(rtti::context& ctx, const frame_times& /*times*/)
{
    take_finished(ctx);
    request_stale_types(ctx);
}

void foliage_impostor_baker::request_stale_types(rtti::context& ctx)
{
    const auto now = std::chrono::steady_clock::now();
    if(now - last_stale_check_ < std::chrono::duration<double>(FOLIAGE_STALE_IMPOSTOR_CHECK_SECONDS))
    {
        return;
    }
    last_stale_check_ = now;
    // A bake writes the project's files: none while playing.
    if(ctx.get_cached<play_mode>().is_active())
    {
        return;
    }
    auto* scn = ctx.get_cached<editing_manager>().get_active_scene(ctx);
    if(scn == nullptr || !scn->registry)
    {
        return;
    }
    auto& am = ctx.get_cached<asset_manager>();
    // Each type once: components share types, and a Generate puts its rules' types in the palette.
    std::set<hpp::uuid> seen;
    const auto look_at = [&](const asset_handle<foliage_type>& type)
    {
        if(type && seen.insert(type.uid()).second)
        {
            request_if_stale(am, type);
        }
    };
    for(const auto entity : scn->registry->view<foliage_component>())
    {
        // The palette, and the types the rules grow: an Around Camera rule's are not in the palette.
        const auto& component = scn->registry->get<foliage_component>(entity);
        for(const auto& type : component.get_types())
        {
            look_at(type);
        }
        for(const auto& rule : component.get_placement_rules())
        {
            look_at(rule.type);
        }
    }
}

void foliage_impostor_baker::delay_stale_request(const hpp::uuid& uid)
{
    if(auto found = stale_requested_.find(uid); found != stale_requested_.end())
    {
        found->second.retry_at = std::chrono::steady_clock::now() + FOLIAGE_STALE_IMPOSTOR_RETRY;
    }
}

void foliage_impostor_baker::request_if_stale(asset_manager& am, const asset_handle<foliage_type>& type)
{
    // The running bake's type waits for it to end: what the bake shows is known only then.
    const auto definition = type ? type.try_get() : nullptr;
    if(running_.uid() == type.uid() || !definition || asset_handle<foliage_type>::is_empty(definition) ||
       !definition->use_impostor || !definition->mesh_asset)
    {
        return;
    }
    const auto mesh_ptr = definition->mesh_asset.try_get();
    if(!mesh_ptr || asset_handle<mesh>::is_empty(mesh_ptr) ||
       has_current_foliage_impostor(*definition, mesh_ptr->get_bounds(), mesh_ptr->get_canopy_normals()))
    {
        return;
    }
    // Once for what the bake would show; a bake that did not finish is tried again after a while, not every look.
    const uint64_t source = get_foliage_impostor_source(*definition, mesh_ptr->get_bounds(), mesh_ptr->get_canopy_normals());
    const auto found = stale_requested_.find(type.uid());
    const bool is_asked = found != stale_requested_.end() && found->second.source == source &&
                          (!found->second.retry_at || std::chrono::steady_clock::now() < *found->second.retry_at);
    if(is_asked)
    {
        return;
    }
    // An atlas edited by hand is kept by every bake, so the impostor stays as it is until the edit is undone.
    for(const auto* atlas : {&definition->impostor_color, &definition->impostor_normal, &definition->impostor_subsurface})
    {
        if(*atlas && asset_actions::get_generated_status(am, atlas->uid()).is_edited)
        {
            return;
        }
    }
    auto& requested = stale_requested_[type.uid()];
    requested = {source, {}};
    APPLOG_INFO("The impostor of {} no longer shows what its plants draw: it is baked again.", type.id());
    request(type);
}

void foliage_impostor_baker::on_frame_render(rtti::context& ctx, const frame_times& /*times*/)
{
    start_next(ctx);
}

void foliage_impostor_baker::start_next(rtti::context& ctx)
{
    if(running_ || queue_.empty())
    {
        return;
    }
    const auto type_handle = queue_.front();
    const auto now = std::chrono::steady_clock::now();
    if(!is_waiting_)
    {
        is_waiting_ = true;
        wait_start_ = now;
    }
    const auto give_up = [&](const std::string& reason)
    {
        APPLOG_WARNING("The impostor of {} was not baked: {}", type_handle.id(), reason);
        delay_stale_request(type_handle.uid());
        queue_.pop_front();
        is_waiting_ = false;
    };
    auto type = type_handle.try_get();
    auto mesh_ptr = type && !asset_handle<foliage_type>::is_empty(type) && type->mesh_asset ? type->mesh_asset.try_get() : nullptr;
    const bool has_mesh = mesh_ptr && !asset_handle<mesh>::is_empty(mesh_ptr);
    rendering::impostor_bake_request request;
    if(has_mesh)
    {
        request.mesh_ptr = mesh_ptr;
        request.materials = get_slot_materials(*type, *mesh_ptr);
        request.layout = get_foliage_impostor_layout(*type);
        request.frame_size = std::clamp(type->impostor_frame_size, 16u, 512u);
    }
    // Every material loaded and ready to draw as it is: a bake taken while a texture still loads keeps the default
    // texture in the atlas for good.
    const bool are_materials_loaded = std::all_of(request.materials.begin(),
                                                  request.materials.end(),
                                                  [](const std::shared_ptr<material>& mat)
                                                  {
                                                      const auto* graph = mat ? mat->safe_cast<graph_material>() : nullptr;
                                                      return mat != nullptr && (graph == nullptr || graph->is_ready_to_draw());
                                                  });
    if(!pipeline_ && has_mesh && are_materials_loaded)
    {
        pipeline_ = std::make_unique<rendering::deferred>();
    }
    const auto source = has_mesh ? get_foliage_impostor_source(*type, mesh_ptr->get_bounds(), mesh_ptr->get_canopy_normals()) : 0;
    const auto frames = request.layout.frames;
    auto* pool = ctx.get_cached<threader>().pool.get();
    const auto finished = finished_;
    const bool is_started =
        has_mesh && are_materials_loaded && pipeline_ &&
        pipeline_->bake_impostor(request,
                                 [finished, pool, type_handle, source, frames](rendering::impostor_bake_result&& result)
                                 {
                                     auto atlases = std::make_shared<rendering::impostor_bake_result>(std::move(result));
                                     pool->schedule(tpp::job_desc{"Bake Impostor", type_handle.id()},
                                                    [finished, atlases, type_handle, source, frames]()
                                                    {
                                                        finished_bake bake;
                                                        bake.type = type_handle;
                                                        bake.source = source;
                                                        widen_foliage_impostor_roughness(atlases->color,
                                                                                         atlases->normal,
                                                                                         atlases->size,
                                                                                         frames,
                                                                                         FOLIAGE_IMPOSTOR_SPREAD_REACH);
                                                        dilate_foliage_impostor_atlases(atlases->color,
                                                                                        atlases->normal,
                                                                                        atlases->subsurface,
                                                                                        atlases->size,
                                                                                        frames,
                                                                                        IMPOSTOR_DILATION_PASSES);
                                                        bake.far_colour = get_foliage_impostor_far_colour(atlases->color);
                                                        bake.color_png = encode_png(atlases->color, atlases->size);
                                                        bake.normal_png = encode_png(atlases->normal, atlases->size);
                                                        bake.subsurface_png = encode_png(atlases->subsurface, atlases->size);
                                                        if(bake.color_png.empty() || bake.normal_png.empty() || bake.subsurface_png.empty())
                                                        {
                                                            bake.error = "its atlases could not be encoded";
                                                        }
                                                        finished->enqueue(std::move(bake));
                                                    });
                                 });
    if(is_started)
    {
        running_ = type_handle;
        queue_.pop_front();
        is_waiting_ = false;
        return;
    }
    if(type && !asset_handle<foliage_type>::is_empty(type) && !type->mesh_asset)
    {
        give_up("the type draws no mesh.");
        return;
    }
    if(now - wait_start_ > IMPOSTOR_MAX_WAIT)
    {
        give_up("its mesh, its materials or their programs did not get ready.");
    }
}

void foliage_impostor_baker::take_finished(rtti::context& ctx)
{
    finished_bake bake;
    while(finished_->try_dequeue(bake))
    {
        if(running_.uid() == bake.type.uid())
        {
            running_ = {};
        }
        if(!bake.error.empty())
        {
            APPLOG_WARNING("The impostor of {} was not baked: {}.", bake.type.id(), bake.error);
            delay_stale_request(bake.type.uid());
            continue;
        }
        auto type = bake.type.try_get();
        if(!type || asset_handle<foliage_type>::is_empty(type))
        {
            delay_stale_request(bake.type.uid());
            continue;
        }
        auto& am = ctx.get_cached<asset_manager>();
        const auto source_uid = bake.type.uid();
        auto color = write_atlas(am, get_atlas_path(bake.type, "Color"), source_uid, bake.color_png, make_atlas_importer(true));
        auto normal = write_atlas(am, get_atlas_path(bake.type, "Normal"), source_uid, bake.normal_png, make_atlas_importer(false));
        auto subsurface =
            write_atlas(am, get_atlas_path(bake.type, "Subsurface"), source_uid, bake.subsurface_png, make_atlas_importer(false));
        if(!color.texture || !normal.texture || !subsurface.texture)
        {
            APPLOG_WARNING("The impostor of {} was baked but its atlases could not be written.", bake.type.id());
            delay_stale_request(bake.type.uid());
            continue;
        }
        type->impostor_color = color.texture;
        type->impostor_normal = normal.texture;
        type->impostor_subsurface = subsurface.texture;
        // An atlas the bake kept as edited does not show this bake: the impostor stays out of date until it is retaken.
        const bool holds_bake = color.holds_bake && normal.holds_bake && subsurface.holds_bake;
        if(holds_bake)
        {
            type->impostor_source = bake.source;
        }
        // The far canopy's colour comes from this bake's colour atlas, while the type keeps it.
        if(color.holds_bake)
        {
            type->impostor_far_colour = bake.far_colour;
        }
        // Saved as it is: through save_foliage_type an atlas kept as edited would queue the same bake again.
        if(!asset_writer::atomic_save_to_file(bake.type.id(), bake.type))
        {
            APPLOG_WARNING("The impostor of {} was baked but the type could not be saved.", bake.type.id());
            delay_stale_request(bake.type.uid());
            continue;
        }
        if(holds_bake)
        {
            APPLOG_INFO("Baked the impostor of {}.", bake.type.id());
        }
    }
}

} // namespace unravel
