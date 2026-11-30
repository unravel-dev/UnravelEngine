#include "foliage_system.h"

#include <engine/ecs/scene.h>
#include <engine/foliage/ecs/components/foliage_component.h>
#include <engine/foliage/foliage_culling.h>
#include <engine/foliage/foliage_gpu_store.h>
#include <engine/foliage/foliage_store.h>
#include <engine/foliage/foliage_type.h>
#include <engine/rendering/material.h>
#include <engine/rendering/mesh.h>
#include <engine/rendering/model.h>

#include <graphics/graphics.h>
#include <graphics/texture.h>
#include <logging/logging.h>

namespace unravel
{

namespace
{
/// Render frames a store's GPU copy lives without a draw before it is let go.
constexpr uint32_t FOLIAGE_GPU_IDLE_FRAMES = 300;
/// Render frames a mesh's cached node transforms live without a draw.
constexpr uint32_t FOLIAGE_MESH_IDLE_FRAMES = 600;
/// Gives @p draw its type's impostor atlases, while the type draws a current impostor and all three are loaded; none
/// before that, so its plants draw the coarsest LOD until the atlases are there.
void take_foliage_impostor(foliage_type_draw& draw)
{
    draw.impostor_color.reset();
    draw.impostor_normal.reset();
    draw.impostor_subsurface.reset();
    draw.impostor_lod = FOLIAGE_NO_IMPOSTOR;
    if(!has_current_foliage_impostor(*draw.type, draw.mesh_ptr->get_bounds()))
    {
        return;
    }
    const auto take = [](const asset_handle<gfx::texture>& handle) -> std::shared_ptr<gfx::texture>
    {
        auto texture = handle.try_get();
        return texture && !asset_handle<gfx::texture>::is_empty(texture) ? texture : nullptr;
    };
    auto color = take(draw.type->impostor_color);
    auto normal = take(draw.type->impostor_normal);
    auto subsurface = take(draw.type->impostor_subsurface);
    if(color && normal && subsurface)
    {
        draw.impostor_color = std::move(color);
        draw.impostor_normal = std::move(normal);
        draw.impostor_subsurface = std::move(subsurface);
    }
}

} // namespace

foliage_system::foliage_system() = default;
foliage_system::~foliage_system() = default;

auto foliage_system::init(rtti::context& ctx) -> bool
{
    APPLOG_TRACE("{}::{}", hpp::type_name_str(*this), __func__);
    return true;
}

auto foliage_system::deinit(rtti::context& ctx) -> bool
{
    APPLOG_TRACE("{}::{}", hpp::type_name_str(*this), __func__);
    // The GPU copies hold raw bgfx handles: they go before the renderer does.
    gpu_stores_.clear();
    meshes_.clear();
    return true;
}

void foliage_system::on_frame_update(scene& scn, const frame_times& /*times*/)
{
    auto& registry = *scn.registry;
    auto view = registry.view<foliage_component>();
    if(view.begin() == view.end())
    {
        return;
    }
    for(const auto entity : view)
    {
        const auto& component = view.get<foliage_component>(entity);
        // try_get starts the load of a handle a scene registered deferred.
        (void)component.get_store().try_get();
        for(const auto& type_handle : component.get_types())
        {
            if(const auto type = type_handle.try_get())
            {
                (void)type->mesh_asset.try_get();
            }
        }
    }
}

auto foliage_system::get_mesh_entry(const std::shared_ptr<mesh>& mesh_ptr) -> mesh_cache_entry&
{
    auto& entry = meshes_[mesh_ptr.get()];
    if(entry.mesh_ptr.lock() != mesh_ptr)
    {
        entry = {};
        entry.mesh_ptr = mesh_ptr;
        const uint32_t lod_count = std::max(mesh_ptr->get_lod_count(), 1u);
        entry.node_transforms.resize(lod_count);
        for(uint32_t lod = 0; lod < lod_count; ++lod)
        {
            for(const auto& node : mesh_ptr->get_submesh_node_transforms(lod))
            {
                entry.node_transforms[lod].push_back(node.get_matrix());
            }
        }
        entry.imported_materials = mesh_ptr->get_imported_materials();
    }
    entry.used_frame = gfx::get_render_frame();
    return entry;
}

auto foliage_system::prepare(const foliage_component& component,
                             const math::mat4& world,
                             foliage_select_input& input,
                             std::vector<foliage_type_draw>& types,
                             foliage_gpu_store*& gpu) -> bool
{
    gpu = nullptr;
    types.clear();
    input.types.clear();
    const auto& store_handle = component.get_store();
    if(!store_handle)
    {
        return false;
    }
    auto store = find_store(store_handle);
    if(!store)
    {
        return false;
    }
    auto& entry = gpu_stores_[store_handle.uid()];
    if(!entry)
    {
        entry = std::make_unique<foliage_gpu_store>();
    }
    entry->sync(*store);
    entry->last_used_frame = gfx::get_render_frame();
    entry->held_store = store;
    gpu = entry.get();

    input.store = store.get();
    input.cells = &gpu->get_cell_infos();
    input.cell_first = &gpu->get_cell_firsts();
    input.world = world;
    input.density = component.get_density_scale();
    input.distance_scale = component.get_distance_scale();
    input.hidden = component.get_hidden_instances().empty() ? nullptr : &component.get_hidden_instances();

    bool any_drawn = false;
    const auto& palette = component.get_types();
    types.resize(palette.size());
    input.types.resize(palette.size());
    for(size_t t = 0; t < palette.size(); ++t)
    {
        auto& draw = types[t];
        auto& select = input.types[t];
        draw.type = palette[t].try_get();
        if(!draw.type || asset_handle<foliage_type>::is_empty(draw.type))
        {
            continue;
        }
        draw.mesh_ptr = draw.type->mesh_asset.try_get();
        if(!draw.mesh_ptr || asset_handle<mesh>::is_empty(draw.mesh_ptr))
        {
            draw.mesh_ptr.reset();
            continue;
        }
        auto& mesh_entry = get_mesh_entry(draw.mesh_ptr);
        draw.node_transforms = &mesh_entry.node_transforms;
        const size_t slots = draw.mesh_ptr->get_data_groups_count();
        draw.materials.assign(slots, nullptr);
        for(size_t slot = 0; slot < slots; ++slot)
        {
            auto mat = get_foliage_slot_material(*draw.type, mesh_entry.imported_materials, slot).try_get();
            if(mat && !asset_handle<material>::is_empty(mat))
            {
                draw.materials[slot] = mat;
            }
        }
        const auto& bounds = draw.mesh_ptr->get_bounds();
        take_foliage_impostor(draw);
        const bool with_impostor = draw.impostor_color != nullptr;
        select.is_drawn = true;
        select.lods.prepare(*draw.type, std::min(draw.mesh_ptr->get_lod_count(), FOLIAGE_MAX_LODS), with_impostor);
        draw.impostor_lod = with_impostor ? select.lods.impostor_lod : FOLIAGE_NO_IMPOSTOR;
        select.center = bounds.get_center();
        select.radius = math::length(bounds.get_extents());
        select.max_distance = draw.type->max_distance;
        select.casts_shadows = draw.type->casts_shadows && component.casts_shadows;
        select.shadow_distance = draw.type->shadow_distance;
        any_drawn = true;
    }
    return any_drawn;
}

void foliage_system::release_idle()
{
    const uint32_t frame = gfx::get_render_frame();
    if(frame == released_frame_)
    {
        return;
    }
    released_frame_ = frame;
    for(auto it = gpu_stores_.begin(); it != gpu_stores_.end();)
    {
        if(frame - it->second->last_used_frame > FOLIAGE_GPU_IDLE_FRAMES)
        {
            it = gpu_stores_.erase(it);
        }
        else
        {
            ++it;
        }
    }
    for(auto it = meshes_.begin(); it != meshes_.end();)
    {
        if(it->second.mesh_ptr.expired() || frame - it->second.used_frame > FOLIAGE_MESH_IDLE_FRAMES)
        {
            it = meshes_.erase(it);
        }
        else
        {
            ++it;
        }
    }
}

auto foliage_system::find_store(const asset_handle<foliage_store>& handle) const -> std::shared_ptr<const foliage_store>
{
    if(!handle)
    {
        return {};
    }
    auto store = handle.try_get();
    if(store && !asset_handle<foliage_store>::is_empty(store))
    {
        return store;
    }
    const auto found = gpu_stores_.find(handle.uid());
    return found != gpu_stores_.end() ? found->second->held_store : nullptr;
}

auto foliage_system::find_gpu_store(const hpp::uuid& uid) const -> const foliage_gpu_store*
{
    const auto found = gpu_stores_.find(uid);
    return found != gpu_stores_.end() ? found->second.get() : nullptr;
}

} // namespace unravel
