#include "foliage_brush.h"

#include <editor/assets/asset_actions.h>
#include <editor/editing/actions/composite_action.h>
#include <editor/editing/actions/entity_actions.h>
#include <editor/editing/actions/lambda_actions.h>
#include <editor/editing/editing_manager.h>
#include <editor/editing/stroke_step.h>

#include <engine/assets/asset_manager.h>
#include <engine/assets/impl/asset_extensions.h>
#include <engine/assets/impl/asset_writer.h>
#include <engine/ecs/components/id_component.h>
#include <engine/ecs/components/transform_component.h>
#include <engine/ecs/scene.h>
#include <engine/engine.h>
#include <engine/foliage/ecs/components/foliage_component.h>
#include <engine/foliage/ecs/systems/foliage_system.h>
#include <engine/foliage/foliage_gpu_store.h>
#include <engine/foliage/foliage_scatter.h>
#include <engine/foliage/foliage_type.h>
#include <engine/meta/foliage/foliage_type.hpp>
#include <engine/play_mode.h>
#include <engine/rendering/ecs/components/model_component.h>
#include <engine/rendering/mesh.h>
#include <engine/terrain/ecs/components/terrain_component.h>

#include <filesystem/filesystem.h>
#include <logging/logging.h>

#include <entt/entity/registry.hpp>

#include <algorithm>
#include <cmath>
#include <set>

namespace unravel
{

namespace
{
constexpr const char* FOLIAGE_STORE_FOLDER = "app:/data/Foliage/";
/// The most candidate spots a paint dab tries per plant it still wants.
constexpr int FOLIAGE_ATTEMPTS_PER_PLANT = 6;
/// The most plants one dab places of one type, so a large brush fills over a few frames.
constexpr int FOLIAGE_MAX_PLANTS_PER_DAB = 64;

auto get_foliage_world(entt::handle entity) -> math::mat4
{
    const auto* transform = entity.try_get<transform_component>();
    return transform != nullptr ? math::mat4(transform->get_transform_global().get_matrix()) : math::mat4(1.0f);
}

/// The largest scale @p world gives a length.
auto get_foliage_world_scale(const math::mat4& world) -> float
{
    return std::max({math::length(math::vec3(world[0])), math::length(math::vec3(world[1])), math::length(math::vec3(world[2]))});
}

/// The smallest scale @p world gives a length: a world radius divided by it reaches every component-space point the
/// world circle holds, however unevenly the axes are scaled.
auto get_foliage_world_min_scale(const math::mat4& world) -> float
{
    const float scale =
        std::min({math::length(math::vec3(world[0])), math::length(math::vec3(world[1])), math::length(math::vec3(world[2]))});
    return std::max(scale, 1e-6f);
}

/// Whether world @p a and @p b lie within @p radius of each other across x and z.
auto is_within_column(const math::vec3& a, const math::vec3& b, float radius) -> bool
{
    const float dx = a.x - b.x;
    const float dz = a.z - b.z;
    return dx * dx + dz * dz <= radius * radius;
}

/// A world-space plant in the space whose world matrix is @p world.
auto foliage_to_local(const math::mat4& world, const foliage_world_instance& item) -> foliage_placement
{
    const math::mat4 inverse = glm::inverse(world);
    foliage_placement placement;
    placement.position = math::vec3(inverse * math::vec4(item.position, 1.0f));
    const float world_scale = get_foliage_world_scale(world);
    placement.scale = world_scale > 0.0f ? item.scale / world_scale : item.scale;
    // The plant's turn, carried into the component's space and taken apart there again.
    math::mat3 rotation = math::mat3(inverse) * foliage_rotation(math::normalize(item.up), item.yaw);
    for(int column = 0; column < 3; ++column)
    {
        const float length = math::length(rotation[column]);
        rotation[column] = length > 0.0f ? rotation[column] / length : rotation[column];
    }
    foliage_decompose_rotation(math::quat_cast(rotation), placement.up, placement.yaw);
    placement.type = item.type;
    placement.id = item.id;
    placement.flags = foliage_flag_painted;
    return placement;
}

/// @p component's palette with the type of every Generated rule in it, added at its end where missing.
auto get_palette_with_rule_types(const foliage_component& component) -> std::vector<asset_handle<foliage_type>>
{
    return make_foliage_scatter_palette(component.get_placement_rules(), foliage_placement_mode::generated, component.get_types());
}

/// The scatter sources of @p component's Generated rules over @p terrain, their types indexed in @p palette.
auto make_generated_rule_sources(const foliage_component& component,
                                 const terrain_component& terrain,
                                 const std::vector<asset_handle<foliage_type>>& palette) -> std::vector<foliage_scatter_source>
{
    // An editor action: the rules' types load now, for their placement settings; the loads are held until the sources
    // are made.
    std::vector<std::shared_ptr<foliage_type>> held;
    const auto resolve = [&held](const asset_handle<foliage_type>& handle) -> const foliage_type*
    {
        auto type = handle ? handle.get() : nullptr;
        if(!type || asset_handle<foliage_type>::is_empty(type))
        {
            return nullptr;
        }
        held.push_back(type);
        return type.get();
    };
    return make_foliage_scatter_sources(component.get_placement_rules(),
                                        foliage_placement_mode::generated,
                                        resolve,
                                        palette,
                                        terrain.get_layers().size());
}

/// The cells of @p store holding a generated plant.
auto get_generated_cells(const foliage_store& store) -> std::vector<std::pair<int32_t, int32_t>>
{
    std::vector<std::pair<int32_t, int32_t>> cells;
    for(const auto& cell : store.get_cells())
    {
        const bool holds = std::any_of(cell.instances.begin(),
                                       cell.instances.end(),
                                       [](const foliage_instance& instance)
                                       {
                                           return (instance.flags & foliage_flag_generated) != 0;
                                       });
        if(holds)
        {
            cells.emplace_back(cell.x, cell.z);
        }
    }
    return cells;
}

/// Whether @p a and @p b name the same types in the same order.
auto is_same_palette(const std::vector<asset_handle<foliage_type>>& a, const std::vector<asset_handle<foliage_type>>& b) -> bool
{
    return std::equal(a.begin(),
                      a.end(),
                      b.begin(),
                      b.end(),
                      [](const asset_handle<foliage_type>& x, const asset_handle<foliage_type>& y)
                      {
                          return x.uid() == y.uid();
                      });
}

/// A component-space plant in world space.
auto foliage_to_world(const math::mat4& world, const foliage_placement& placement) -> foliage_world_instance
{
    foliage_world_instance item;
    item.id = placement.id;
    item.type = placement.type;
    item.position = math::vec3(world * math::vec4(placement.position, 1.0f));
    item.scale = placement.scale * get_foliage_world_scale(world);
    math::mat3 rotation = math::mat3(world) * foliage_rotation(placement.up, placement.yaw);
    for(int column = 0; column < 3; ++column)
    {
        const float length = math::length(rotation[column]);
        rotation[column] = length > 0.0f ? rotation[column] / length : rotation[column];
    }
    foliage_decompose_rotation(math::quat_cast(rotation), item.up, item.yaw);
    return item;
}

auto foliage_entity_id_text(entt::handle entity) -> std::string
{
    const auto* id = entity.try_get<id_component>();
    return id != nullptr ? hpp::to_string(id->id) : std::string{};
}

/// The grid places of the cells of @p store that the circle of @p radius around component-space @p centre meets.
auto foliage_cells_in_circle(const foliage_store& store, const math::vec3& centre, float radius) -> std::vector<std::pair<int32_t, int32_t>>
{
    std::vector<std::pair<int32_t, int32_t>> cells;
    const float size = store.get_cell_size();
    const auto x0 = int32_t(std::floor((centre.x - radius) / size));
    const auto x1 = int32_t(std::floor((centre.x + radius) / size));
    const auto z0 = int32_t(std::floor((centre.z - radius) / size));
    const auto z1 = int32_t(std::floor((centre.z + radius) / size));
    for(int32_t z = z0; z <= z1; ++z)
    {
        for(int32_t x = x0; x <= x1; ++x)
        {
            cells.emplace_back(x, z);
        }
    }
    return cells;
}

/// The indices of the cells of @p store that the circle of @p radius around component-space @p centre meets; every cell
/// for a radius below 0.
auto foliage_cells_near(const foliage_store& store, const math::vec3& centre, float radius) -> std::vector<size_t>
{
    std::vector<size_t> cells;
    if(radius < 0.0f)
    {
        cells.resize(store.get_cells().size());
        for(size_t c = 0; c < cells.size(); ++c)
        {
            cells[c] = c;
        }
        return cells;
    }
    for(const auto& place : foliage_cells_in_circle(store, centre, radius))
    {
        const int index = store.find_cell(place.first, place.second);
        if(index >= 0)
        {
            cells.push_back(size_t(index));
        }
    }
    return cells;
}

auto foliage_same_plants(const std::vector<foliage_placement>& a, const std::vector<foliage_placement>& b) -> bool
{
    if(a.size() != b.size())
    {
        return false;
    }
    for(size_t i = 0; i < a.size(); ++i)
    {
        if(a[i].id != b[i].id)
        {
            return false;
        }
    }
    return true;
}

/// A hash of every cell of @p store: what tells two contents of a store apart.
auto foliage_store_content_hash(const foliage_store& store) -> uint64_t
{
    uint64_t hash = 0xcbf29ce484222325ull ^ store.get_cells().size();
    for(size_t c = 0; c < store.get_cells().size(); ++c)
    {
        hash = (hash ^ store.get_cell_hash(c)) * 0x100000001b3ull;
    }
    return hash;
}

/// The most earlier writes of a store the brush tells a stale read back by.
constexpr size_t FOLIAGE_KEPT_WRITE_HASHES = 64;

/// The model entities among @p entities, once each, the Foliage entity itself left out.
auto foliage_convertible_models(const std::vector<entt::handle>& entities, entt::handle foliage) -> std::vector<entt::handle>
{
    std::vector<entt::handle> models;
    std::set<entt::entity> seen;
    for(const auto& entity : entities)
    {
        if(entity && entity != foliage && entity.all_of<model_component, transform_component>() && seen.insert(entity.entity()).second)
        {
            models.push_back(entity);
        }
    }
    return models;
}

/// Whether @p a and @p b name the same materials, slot by slot.
auto foliage_same_materials(const std::vector<asset_handle<material>>& a, const std::vector<asset_handle<material>>& b) -> bool
{
    if(a.size() != b.size())
    {
        return false;
    }
    for(size_t i = 0; i < a.size(); ++i)
    {
        if(a[i].uid() != b[i].uid())
        {
            return false;
        }
    }
    return true;
}
} // namespace

auto foliage_brush_service::init(rtti::context& ctx) -> bool
{
    APPLOG_TRACE("{}::{}", hpp::type_name_str(*this), __func__);
    return true;
}

auto foliage_brush_service::deinit(rtti::context& ctx) -> bool
{
    APPLOG_TRACE("{}::{}", hpp::type_name_str(*this), __func__);
    changes_.clear();
    return true;
}

auto foliage_brush_service::get_store_key(entt::handle foliage) -> std::string
{
    return std::string(FOLIAGE_STORE_FOLDER) + foliage_entity_id_text(foliage) + " Instances" + ex::get_format<foliage_store>();
}

auto foliage_brush_service::find_ground(entt::registry& registry, const math::vec3& at, math::vec3& point, math::vec3& normal) -> bool
{
    bool found = false;
    float nearest = 0.0f;
    registry.view<terrain_component, active_component>().each(
        [&](auto /*entity*/, const terrain_component& terrain, auto&& /*active*/)
        {
            const auto height = terrain.sample_height(at);
            if(!height)
            {
                return;
            }
            const float gap = std::abs(*height - at.y);
            if(!found || gap < nearest)
            {
                found = true;
                nearest = gap;
                point = math::vec3(at.x, *height, at.z);
                normal = terrain.sample_normal(at);
            }
        });
    return found;
}

auto foliage_brush_service::get_store(rtti::context& ctx, entt::handle foliage, bool create, std::string* error, bool* made)
    -> std::shared_ptr<foliage_store>
{
    auto& component = foliage.get<foliage_component>();
    if(made != nullptr)
    {
        *made = false;
    }
    if(!component.get_store() && create)
    {
        const std::string key = get_store_key(foliage);
        fs::path absolute = fs::absolute(fs::resolve_protocol(key));
        fs::error_code ec;
        fs::create_directories(absolute.parent_path(), ec);
        // A file at the path holds the plants of a store the component let go of: it stays, and the new store takes
        // a free name beside it.
        if(fs::exists(absolute, ec))
        {
            absolute = asset_actions::get_free_copy_path(absolute.parent_path(), absolute.stem().string(), absolute.extension().string());
        }
        auto handle = asset_actions::create_foliage_store(ctx, absolute);
        if(!handle)
        {
            if(error != nullptr)
            {
                *error = "The store of the foliage instances could not be written at " + key + ".";
            }
            return {};
        }
        component.set_store(handle);
        if(made != nullptr)
        {
            *made = true;
        }
    }
    const auto& handle = component.get_store();
    if(!handle)
    {
        if(error != nullptr)
        {
            *error = "The Foliage component has no instances yet.";
        }
        return {};
    }
    auto store = resolve_store(handle);
    if(!store)
    {
        if(error != nullptr)
        {
            *error = "The store of the foliage instances did not load: " + handle.id() + ".";
        }
        return {};
    }
    return store;
}

auto foliage_brush_service::resolve_store(const asset_handle<foliage_store>& handle) -> std::shared_ptr<foliage_store>
{
    if(!handle)
    {
        return {};
    }
    auto store = handle.get();
    if(!store || asset_handle<foliage_store>::is_empty(store))
    {
        return {};
    }
    auto found = written_.find(handle.uid());
    if(found == written_.end() || !found->second.live || found->second.live == store)
    {
        return store;
    }
    auto& written = found->second;
    const uint64_t hash = foliage_store_content_hash(*store);
    const bool is_stale = hash != written.last_hash &&
                          std::find(written.earlier_hashes.begin(), written.earlier_hashes.end(), hash) != written.earlier_hashes.end();
    if(is_stale)
    {
        // A read of an older write: the newest content goes back in; the renderer uploads the cells that differ.
        *store = *written.live;
    }
    written.live = store;
    return store;
}

auto foliage_brush_service::write_store(const asset_handle<foliage_store>& handle) -> bool
{
    auto store = resolve_store(handle);
    if(!store)
    {
        return false;
    }
    auto& written = written_[handle.uid()];
    written.handle = handle;
    if(written.last_hash != 0)
    {
        written.earlier_hashes.push_back(written.last_hash);
        if(written.earlier_hashes.size() > FOLIAGE_KEPT_WRITE_HASHES)
        {
            written.earlier_hashes.erase(written.earlier_hashes.begin());
        }
    }
    written.last_hash = foliage_store_content_hash(*store);
    written.live = store;
    if(!asset_writer::atomic_save_to_file(handle.id(), handle))
    {
        APPLOG_ERROR("The foliage instances could not be written to {}.", handle.id());
        return false;
    }
    return true;
}

void foliage_brush_service::check_reloads()
{
    for(auto& [uid, written] : written_)
    {
        if(written.live && written.handle)
        {
            const auto current = written.handle.try_get();
            if(current && current != written.live && !asset_handle<foliage_store>::is_empty(current))
            {
                resolve_store(written.handle);
            }
        }
    }
}

auto foliage_brush_service::begin(rtti::context& ctx, entt::handle foliage, std::string* error) -> std::shared_ptr<foliage_store>
{
    if(in_stroke_ && foliage != stroke_entity_)
    {
        end_stroke(ctx);
    }
    bool made = false;
    auto store = get_store(ctx, foliage, true, error, &made);
    if(!store)
    {
        return {};
    }
    if(!in_stroke_)
    {
        in_stroke_ = true;
        stroke_entity_ = foliage;
        stroke_store_ = foliage.get<foliage_component>().get_store();
        stroke_object_ = store;
        stroke_made_store_ = made;
        stroke_changes_types_ = false;
        stroke_types_before_.clear();
        changes_.clear();
        stroke_name_.clear();
    }
    else if(store != stroke_object_)
    {
        // The store was read again from its file while the stroke went on: the stroke's cells, as the stroke left them
        // in the object it edited, go into the new one.
        if(stroke_object_)
        {
            record_after(*stroke_object_);
        }
        for(const auto& [place, change] : changes_)
        {
            store->set_cell(place.first, place.second, change.after);
        }
        stroke_object_ = store;
    }
    return store;
}

void foliage_brush_service::remember(const foliage_store& store, const std::vector<std::pair<int32_t, int32_t>>& cells)
{
    for(const auto& place : cells)
    {
        if(changes_.count(place) != 0)
        {
            continue;
        }
        auto& change = changes_[place];
        const int index = store.find_cell(place.first, place.second);
        change.before = index >= 0 ? store.decode_cell(size_t(index)) : std::vector<foliage_placement>{};
        change.after = change.before;
    }
}

void foliage_brush_service::record_after(const foliage_store& store)
{
    for(auto& [place, change] : changes_)
    {
        const int index = store.find_cell(place.first, place.second);
        change.after = index >= 0 ? store.decode_cell(size_t(index)) : std::vector<foliage_placement>{};
    }
}

auto foliage_brush_service::paint_dab(entt::handle foliage, foliage_store& store, const foliage_brush_settings& brush, const math::vec3& point)
    -> size_t
{
    auto& component = foliage.get<foliage_component>();
    auto& registry = *foliage.registry();
    const math::mat4 world = get_foliage_world(foliage);
    const math::mat4 inverse = glm::inverse(world);
    const float min_scale = get_foliage_world_min_scale(world);
    const math::vec3 centre_local = math::vec3(inverse * math::vec4(point, 1.0f));
    const float radius = std::max(brush.radius, 0.01f);
    std::uniform_real_distribution<float> unit(0.0f, 1.0f);

    std::vector<foliage_placement> placed;
    for(const uint16_t type_index : brush.types)
    {
        if(type_index >= component.get_types().size())
        {
            continue;
        }
        const auto type = component.get_types()[type_index].get();
        if(!type || asset_handle<foliage_type>::is_empty(type))
        {
            continue;
        }
        // The plants of this type already nearby: the dab fills up to the density and keeps their spacing.
        const float spacing = std::max(type->min_spacing, 0.0f);
        std::vector<math::vec3> nearby;
        size_t inside = 0;
        for(const size_t index : foliage_cells_near(store, centre_local, (radius + spacing) / min_scale))
        {
            for(const auto& plant : store.decode_cell(index))
            {
                if(plant.type != type_index)
                {
                    continue;
                }
                const math::vec3 at = math::vec3(world * math::vec4(plant.position, 1.0f));
                nearby.push_back(at);
                inside += is_within_column(at, point, radius) ? 1u : 0u;
            }
        }
        for(const auto& plant : placed)
        {
            if(plant.type == type_index)
            {
                nearby.push_back(math::vec3(world * math::vec4(plant.position, 1.0f)));
            }
        }
        const float area = math::pi<float>() * radius * radius;
        const auto target = int(std::lround(std::max(type->density, 0.0f) * std::max(brush.density, 0.0f) * area / 100.0f));
        const int wanted = std::min(target - int(inside), FOLIAGE_MAX_PLANTS_PER_DAB);
        if(wanted <= 0)
        {
            continue;
        }
        const float cos_max_slope = std::cos(math::radians(std::clamp(type->max_slope, 0.0f, 90.0f)));
        int added = 0;
        for(int attempt = 0; attempt < wanted * FOLIAGE_ATTEMPTS_PER_PLANT && added < wanted; ++attempt)
        {
            const float angle = unit(random_) * math::two_pi<float>();
            const float distance = std::sqrt(unit(random_)) * radius;
            const math::vec3 probe(point.x + std::cos(angle) * distance, point.y, point.z + std::sin(angle) * distance);
            math::vec3 ground;
            math::vec3 normal;
            if(!find_ground(registry, probe, ground, normal) || normal.y < cos_max_slope)
            {
                continue;
            }
            const bool is_crowded = std::any_of(nearby.begin(),
                                                nearby.end(),
                                                [&](const math::vec3& other)
                                                {
                                                    return math::length2(other - ground) < spacing * spacing;
                                                });
            if(is_crowded)
            {
                continue;
            }
            foliage_world_instance item;
            item.type = type_index;
            item.up = math::normalize(math::mix(math::vec3(0.0f, 1.0f, 0.0f), normal, std::clamp(type->align_to_normal, 0.0f, 1.0f)));
            item.yaw = type->random_yaw ? unit(random_) * math::two_pi<float>() : 0.0f;
            const float low = std::min(type->scale_range.x, type->scale_range.y);
            const float high = std::max(type->scale_range.x, type->scale_range.y);
            item.scale = std::max(low + (high - low) * unit(random_), 0.001f);
            item.position = ground - item.up * type->sink;
            placed.push_back(foliage_to_local(world, item));
            nearby.push_back(ground);
            ++added;
        }
    }
    if(placed.empty())
    {
        return 0;
    }
    std::vector<std::pair<int32_t, int32_t>> cells;
    for(const auto& plant : placed)
    {
        cells.push_back(store.get_cell_coords(plant.position));
    }
    remember(store, cells);
    store.add(placed);
    return placed.size();
}

auto foliage_brush_service::erase_dab(entt::handle foliage,
                                      foliage_store& store,
                                      const foliage_brush_settings& brush,
                                      const math::vec3& point,
                                      bool chosen_only) -> size_t
{
    const math::mat4 world = get_foliage_world(foliage);
    const math::mat4 inverse = glm::inverse(world);
    const math::vec3 centre = math::vec3(inverse * math::vec4(point, 1.0f));
    const float radius = std::max(brush.radius, 0.0f);
    // The cells the world column can reach, however the component is scaled; each plant is tested in world space.
    const float local_radius = radius / get_foliage_world_min_scale(world);
    remember(store, foliage_cells_in_circle(store, centre, local_radius));
    std::vector<foliage_placement> removed;
    store.remove(centre,
                 local_radius,
                 [&](const foliage_placement& plant)
                 {
                     if(chosen_only && std::find(brush.types.begin(), brush.types.end(), plant.type) == brush.types.end())
                     {
                         return false;
                     }
                     return is_within_column(math::vec3(world * math::vec4(plant.position, 1.0f)), point, radius);
                 },
                 &removed);
    return removed.size();
}

auto foliage_brush_service::apply(rtti::context& ctx, entt::handle foliage, const foliage_brush_settings& brush, const math::vec3& point)
    -> size_t
{
    // Painting edits the scene's content: edit mode only.
    if(ctx.has<play_mode>() && ctx.get_cached<play_mode>().is_active())
    {
        return 0;
    }
    if(!foliage || !foliage.all_of<foliage_component>())
    {
        return 0;
    }
    auto store = begin(ctx, foliage, nullptr);
    if(!store)
    {
        return 0;
    }
    const bool erases = brush.mode == foliage_brush_mode::erase || brush.invert;
    if(stroke_name_.empty())
    {
        stroke_name_ = erases ? "Foliage Erase" : "Foliage Paint";
    }
    if(erases)
    {
        const bool chosen_only = brush.mode == foliage_brush_mode::paint || brush.erase_chosen_only;
        return erase_dab(foliage, *store, brush, point, chosen_only);
    }
    return paint_dab(foliage, *store, brush, point);
}

void foliage_brush_service::end_stroke(rtti::context& ctx)
{
    if(!in_stroke_)
    {
        return;
    }
    in_stroke_ = false;
    const auto handle = stroke_store_;
    // Held by uid: an undo of the entity's creation and its redo make it again under another handle.
    const auto entity = entt::make_uhandle(stroke_entity_);
    const bool made_store = stroke_made_store_;
    const bool changes_types = stroke_changes_types_;
    const auto types_before = std::move(stroke_types_before_);
    const auto types_after = changes_types && stroke_entity_ && stroke_entity_.all_of<foliage_component>()
                                 ? stroke_entity_.get<foliage_component>().get_types()
                                 : std::vector<asset_handle<foliage_type>>{};
    // The object the stroke edited holds its cells as it left them, even when the file was read again since: the
    // step then puts them into the object read.
    const auto edited = std::move(stroke_object_);
    stroke_entity_ = {};
    stroke_store_ = {};
    stroke_object_.reset();
    stroke_made_store_ = false;
    stroke_changes_types_ = false;
    stroke_types_before_.clear();
    if(edited)
    {
        record_after(*edited);
    }
    struct change
    {
        int32_t x = 0;
        int32_t z = 0;
        std::vector<foliage_placement> before;
        std::vector<foliage_placement> after;
    };
    auto changes = std::make_shared<std::vector<change>>();
    for(auto& [place, cell] : changes_)
    {
        if(!foliage_same_plants(cell.before, cell.after))
        {
            changes->push_back({place.first, place.second, std::move(cell.before), std::move(cell.after)});
        }
    }
    changes_.clear();
    if((changes->empty() && !made_store && !changes_types) || !handle)
    {
        return;
    }
    // Puts each touched cell back to its plants before or after the stroke and writes the store; a store the stroke
    // made goes off the component before it and comes back after it, and so does a palette it changed.
    const auto set_side =
        [this, handle, entity, made_store, changes_types, types_before, types_after, changes = std::shared_ptr<const std::vector<change>>(changes)](
            bool use_after)
    {
        const auto owner = entity.resolve();
        if(changes_types && owner && owner.all_of<foliage_component>())
        {
            owner.get<foliage_component>().set_types(use_after ? types_after : types_before);
        }
        if(auto store = resolve_store(handle))
        {
            for(const auto& cell : *changes)
            {
                store->set_cell(cell.x, cell.z, use_after ? cell.after : cell.before);
            }
            write_store(handle);
        }
        const auto target = entity.resolve();
        if(made_store && target && target.all_of<foliage_component>())
        {
            target.get<foliage_component>().set_store(use_after ? handle : asset_handle<foliage_store>{});
        }
    };
    record_stroke_step(ctx, stroke_name_.empty() ? std::string("Foliage Paint") : stroke_name_, set_side);
}

auto foliage_brush_service::stroke(rtti::context& ctx,
                                   entt::handle foliage,
                                   const foliage_brush_settings& brush,
                                   const std::vector<math::vec3>& points) -> size_t
{
    size_t changed = 0;
    for(const auto& point : points)
    {
        changed += apply(ctx, foliage, brush, point);
    }
    end_stroke(ctx);
    return changed;
}

auto foliage_brush_service::add_instances(rtti::context& ctx, entt::handle foliage, std::vector<foliage_world_instance>& items, std::string* error)
    -> size_t
{
    if(ctx.has<play_mode>() && ctx.get_cached<play_mode>().is_active())
    {
        if(error != nullptr)
        {
            *error = "Foliage is painted in edit mode: stop play first.";
        }
        return 0;
    }
    if(!foliage || !foliage.all_of<foliage_component>())
    {
        if(error != nullptr)
        {
            *error = "The entity has no Foliage component.";
        }
        return 0;
    }
    if(items.empty())
    {
        return 0;
    }
    end_stroke(ctx);
    auto store = begin(ctx, foliage, error);
    if(!store)
    {
        in_stroke_ = false;
        return 0;
    }
    stroke_name_ = "Foliage Add";
    const math::mat4 world = get_foliage_world(foliage);
    std::vector<foliage_placement> placements;
    placements.reserve(items.size());
    std::vector<std::pair<int32_t, int32_t>> cells;
    for(const auto& item : items)
    {
        placements.push_back(foliage_to_local(world, item));
        placements.back().id = 0;
        cells.push_back(store->get_cell_coords(placements.back().position));
    }
    remember(*store, cells);
    store->add(placements);
    for(size_t i = 0; i < items.size(); ++i)
    {
        items[i].id = placements[i].id;
    }
    end_stroke(ctx);
    return placements.size();
}

auto foliage_brush_service::generate(rtti::context& ctx, entt::handle foliage, std::string* error) -> size_t
{
    const auto fail = [error](std::string reason) -> size_t
    {
        if(error != nullptr)
        {
            *error = std::move(reason);
        }
        return 0;
    };
    if(ctx.has<play_mode>() && ctx.get_cached<play_mode>().is_active())
    {
        return fail("Foliage rules generate in edit mode: stop play first.");
    }
    if(!foliage || !foliage.all_of<foliage_component>())
    {
        return fail("The entity has no Foliage component.");
    }
    auto& component = foliage.get<foliage_component>();
    const auto* terrain = find_foliage_terrain(component);
    if(terrain == nullptr || !terrain->get_data())
    {
        return fail("Placement rules grow on the Terrain of the Foliage component's entity or of a parent of it. None of "
                    "them has one, or its terrain is not baked yet.");
    }
    const auto palette = get_palette_with_rule_types(component);
    const auto sources = make_generated_rule_sources(component, *terrain, palette);
    const double estimate = estimate_foliage_scatter_count(*terrain->get_data(), sources);
    if(estimate > FOLIAGE_MAX_GENERATED_PLANTS)
    {
        return fail(fmt::format("The Generated rules would place about {:.0f} plants over the ground their layers cover, and one "
                                "Generate places {:.0f} at most. Lower their Density, or choose Layers that cover less of the terrain.",
                                estimate,
                                FOLIAGE_MAX_GENERATED_PLANTS));
    }
    const auto plants = generate_foliage_scatter(*terrain->get_data(), sources);

    end_stroke(ctx);
    auto store = begin(ctx, foliage, error);
    if(!store)
    {
        in_stroke_ = false;
        return 0;
    }
    stroke_name_ = "Foliage Generate";
    if(!is_same_palette(palette, component.get_types()))
    {
        stroke_changes_types_ = true;
        stroke_types_before_ = component.get_types();
        component.set_types(palette);
    }
    // The cells of the plants generated before, and of the new ones, are remembered before either changes.
    const math::mat4 world = get_foliage_world(foliage);
    const math::mat4 terrain_to_world = terrain->get_terrain_to_world();
    auto cells = get_generated_cells(*store);
    std::vector<foliage_placement> placements;
    placements.reserve(plants.size());
    for(const auto& plant : plants)
    {
        foliage_world_instance item;
        item.type = plant.type;
        item.position = math::vec3(terrain_to_world * math::vec4(plant.position, 1.0f));
        item.up = plant.up;
        item.yaw = plant.yaw;
        item.scale = plant.scale;
        // The generator's ids: generating the same rules again gives every plant the id it had.
        item.id = plant.id;
        placements.push_back(foliage_to_local(world, item));
        placements.back().flags = foliage_flag_generated;
        cells.push_back(store->get_cell_coords(placements.back().position));
    }
    remember(*store, cells);
    store->remove(math::vec3(0.0f),
                  -1.0f,
                  [](const foliage_placement& plant)
                  {
                      return (plant.flags & foliage_flag_generated) != 0;
                  });
    store->add(placements);
    end_stroke(ctx);
    return placements.size();
}

auto foliage_brush_service::erase_instances(rtti::context& ctx, entt::handle foliage, const std::vector<uint32_t>& ids) -> size_t
{
    if(ids.empty() || (ctx.has<play_mode>() && ctx.get_cached<play_mode>().is_active()) || !foliage || !foliage.all_of<foliage_component>())
    {
        return 0;
    }
    end_stroke(ctx);
    auto store = begin(ctx, foliage, nullptr);
    if(!store)
    {
        in_stroke_ = false;
        return 0;
    }
    stroke_name_ = "Foliage Erase";
    const std::set<uint32_t> wanted(ids.begin(), ids.end());
    // Every cell holding one of the plants is remembered before the removal.
    std::vector<std::pair<int32_t, int32_t>> cells;
    for(const auto& cell : store->get_cells())
    {
        const bool holds = std::any_of(cell.instances.begin(), cell.instances.end(), [&](const auto& instance) { return wanted.count(instance.id) != 0; });
        if(holds)
        {
            cells.emplace_back(cell.x, cell.z);
        }
    }
    remember(*store, cells);
    std::vector<foliage_placement> removed;
    store->remove(math::vec3(0.0f),
                  -1.0f,
                  [&](const foliage_placement& plant)
                  {
                      return wanted.count(plant.id) != 0;
                  },
                  &removed);
    end_stroke(ctx);
    return removed.size();
}

namespace
{
/// The model entities of a conversion, and what each becomes.
struct foliage_convert_items
{
    std::vector<foliage_world_instance> items;
    std::vector<entt::handle> converted;
    /// Models whose scale differs by axis: foliage scales uniformly, so they take the average.
    size_t skewed = 0;
};

/// The Foliage entity a conversion fills: @p foliage, else the scene's first Foliage component, else a new "Foliage"
/// entity made as its own undo step. Empty when none can be made.
auto find_convert_target(editing_manager& em, entt::registry& registry, entt::handle foliage) -> entt::handle
{
    if(foliage)
    {
        return foliage;
    }
    auto view = registry.view<foliage_component>();
    if(view.begin() != view.end())
    {
        return entt::handle(registry, *view.begin());
    }
    auto create = std::make_shared<create_entities_action_t>(
        [&registry]() -> entt::handle
        {
            auto entity = scene::create_entity(registry, "Foliage");
            entity.emplace<foliage_component>();
            return entity;
        });
    em.do_action("Create Foliage", create);
    return create->root_entities.empty() ? entt::handle{} : create->root_entities.front().resolve();
}

/// The folder a conversion makes a type for @p mesh_handle in: beside the mesh when the project owns it, under
/// Foliage/Types for a mesh the engine or the editor ships.
auto get_convert_type_folder(const asset_handle<mesh>& mesh_handle) -> fs::path
{
    const fs::path mesh_path = fs::absolute(fs::resolve_protocol(mesh_handle.id()));
    return asset_actions::is_project_asset(mesh_handle.id()) ? mesh_path.parent_path()
                                                              : fs::absolute(fs::resolve_protocol(std::string(FOLIAGE_STORE_FOLDER) + "Types"));
}

/**
 * @brief The palette entry of @p types that draws @p source's mesh with its materials: an entry drawing them already,
 * else a type beside the mesh (found from an earlier conversion, or made), added to @p types. -1 when none can be made.
 */
auto find_or_make_convert_type(rtti::context& ctx, std::vector<asset_handle<foliage_type>>& types, const model& source) -> int
{
    const auto& mesh_handle = source.resolve_lod(0).mesh_asset;
    if(!mesh_handle)
    {
        return -1;
    }
    auto mesh_ptr = mesh_handle.get();
    const auto imported = mesh_ptr ? mesh_ptr->get_imported_materials() : std::vector<asset_handle<material>>{};
    const auto& shared = source.get_shared_materials();
    // The type names the model's materials only where they differ from what the mesh imported.
    const auto materials = foliage_same_materials(shared, imported) ? std::vector<asset_handle<material>>{} : shared;
    const auto draws_them = [&](const asset_handle<foliage_type>& handle)
    {
        const auto type = handle.get();
        return type && type->mesh_asset.uid() == mesh_handle.uid() && foliage_same_materials(type->materials, materials);
    };
    for(size_t t = 0; t < types.size(); ++t)
    {
        if(draws_them(types[t]))
        {
            return int(t);
        }
    }
    fs::error_code ec;
    const fs::path type_folder = get_convert_type_folder(mesh_handle);
    fs::create_directories(type_folder, ec);
    const std::string stem = fs::path(fs::resolve_protocol(mesh_handle.id())).stem().string();
    fs::path type_path = type_folder / (stem + ex::get_format<foliage_type>());
    asset_handle<foliage_type> type_handle;
    if(fs::exists(type_path, ec))
    {
        type_handle = ctx.get_cached<asset_manager>().get_asset<foliage_type>(fs::convert_to_protocol(type_path).generic_string());
        if(!draws_them(type_handle))
        {
            type_path = asset_actions::get_free_copy_path(type_folder, stem, ex::get_format<foliage_type>());
            type_handle = {};
        }
    }
    if(!type_handle)
    {
        type_handle = asset_actions::create_foliage_type(ctx, type_path, mesh_handle);
        if(!type_handle)
        {
            return -1;
        }
        // The type draws as the models did: their materials, their Cull Screen Size and their shadows.
        auto type = type_handle.get();
        type->materials = materials;
        type->cull_screen_size = source.get_cull_screen_size();
        asset_actions::save_foliage_type(ctx, type_handle);
    }
    // A type found from an earlier conversion may draw assets imported before they became foliage.
    asset_actions::use_foliage_import_settings(ctx, *type_handle.get());
    types.push_back(type_handle);
    return int(types.size() - 1);
}

/// What each model of @p models becomes: an instance at its world place, turn and averaged scale, of the type
/// find_or_make_convert_type gives its mesh in @p types.
auto collect_convert_items(rtti::context& ctx, const std::vector<entt::handle>& models, std::vector<asset_handle<foliage_type>>& types)
    -> foliage_convert_items
{
    foliage_convert_items result;
    for(const auto& entity : models)
    {
        const int type = find_or_make_convert_type(ctx, types, entity.get<model_component>().get_model());
        if(type < 0)
        {
            continue;
        }
        const auto& transform = entity.get<transform_component>().get_transform_global();
        const math::vec3 scale = transform.get_scale();
        const float uniform = (std::abs(scale.x) + std::abs(scale.y) + std::abs(scale.z)) / 3.0f;
        const bool is_skewed = std::abs(scale.x - scale.y) > 0.01f * uniform || std::abs(scale.x - scale.z) > 0.01f * uniform;
        result.skewed += is_skewed ? 1u : 0u;
        foliage_world_instance item;
        item.type = uint16_t(type);
        item.position = transform.get_position();
        item.scale = uniform;
        foliage_decompose_rotation(transform.get_rotation(), item.up, item.yaw);
        result.items.push_back(item);
        result.converted.push_back(entity);
    }
    return result;
}
} // namespace

auto foliage_brush_service::convert_entities(rtti::context& ctx,
                                             entt::handle foliage,
                                             const std::vector<entt::handle>& entities,
                                             std::string* error) -> entt::handle
{
    const auto fail = [&](const std::string& reason) -> entt::handle
    {
        if(error != nullptr)
        {
            *error = reason;
        }
        return {};
    };
    if(ctx.has<play_mode>() && ctx.get_cached<play_mode>().is_active())
    {
        return fail("Models are converted to foliage in edit mode: stop play first.");
    }
    const auto models = foliage_convertible_models(entities, foliage);
    if(models.empty())
    {
        return fail("None of the entities has a Model component to convert.");
    }
    auto& em = ctx.get_cached<editing_manager>();
    editing_manager::undo_scope scope(&em);
    foliage = find_convert_target(em, *models.front().registry(), foliage);
    if(!foliage)
    {
        return fail("The Foliage entity could not be made.");
    }
    if(!foliage.all_of<foliage_component>())
    {
        return fail("The target entity has no Foliage component.");
    }
    auto& component = foliage.get<foliage_component>();
    const auto old_types = component.get_types();
    const auto old_store = component.get_store();
    auto new_types = old_types;
    const auto converted = collect_convert_items(ctx, models, new_types);
    if(converted.items.empty())
    {
        return fail("No Foliage Type could be made for the models' meshes.");
    }
    if(converted.skewed > 0)
    {
        APPLOG_WARNING("{} of the converted models had a scale that differs by axis: foliage scales uniformly, so they "
                       "take the average of their axes.",
                       converted.skewed);
    }

    // The instances go in now, so the step knows each touched cell before and after; the step then puts them back.
    std::string store_error;
    auto store = get_store(ctx, foliage, true, &store_error);
    if(!store)
    {
        return fail(store_error);
    }
    end_stroke(ctx);
    const math::mat4 world = get_foliage_world(foliage);
    std::vector<foliage_placement> placements;
    std::vector<std::pair<int32_t, int32_t>> cells;
    for(const auto& item : converted.items)
    {
        placements.push_back(foliage_to_local(world, item));
        cells.push_back(store->get_cell_coords(placements.back().position));
    }
    changes_.clear();
    remember(*store, cells);
    store->add(placements);
    record_after(*store);
    struct change
    {
        int32_t x = 0;
        int32_t z = 0;
        std::vector<foliage_placement> before;
        std::vector<foliage_placement> after;
    };
    auto changes = std::make_shared<std::vector<change>>();
    for(auto& [place, cell] : changes_)
    {
        changes->push_back({place.first, place.second, std::move(cell.before), std::move(cell.after)});
    }
    changes_.clear();
    const auto store_handle = component.get_store();
    // Held by uid: an undo of the entity's creation and its redo make it again under another handle.
    const auto target_entity = entt::make_uhandle(foliage);
    // The palette, the store the component names and the touched cells, before or after the conversion.
    const auto set_side = [this, target_entity, store_handle, old_store, changes, old_types, new_types](bool use_after)
    {
        const auto target_handle = target_entity.resolve();
        if(target_handle && target_handle.all_of<foliage_component>())
        {
            auto& target = target_handle.get<foliage_component>();
            target.set_types(use_after ? new_types : old_types);
            target.set_store(use_after ? store_handle : old_store);
        }
        auto stored = resolve_store(store_handle);
        if(!stored)
        {
            return;
        }
        for(const auto& cell : *changes)
        {
            stored->set_cell(cell.x, cell.z, use_after ? cell.after : cell.before);
        }
        write_store(store_handle);
    };
    auto sequence = std::make_shared<sequence_action_t>();
    sequence->add_step(
        [set_side]() -> std::shared_ptr<editing_action_t>
        {
            return std::make_shared<tracked_lambda_action_t>(
                [set_side]()
                {
                    set_side(true);
                },
                [set_side]()
                {
                    set_side(false);
                });
        });
    const auto deleted = converted.converted;
    sequence->add_step(
        [deleted, &em]() -> std::shared_ptr<editing_action_t>
        {
            for(const auto& entity : deleted)
            {
                em.forget_entity(entity);
            }
            return std::make_shared<delete_entities_action_t>(deleted);
        });
    em.do_action("Convert to Foliage", sequence);
    APPLOG_INFO("Converted {} models into instances of {} foliage types.", converted.items.size(), new_types.size());
    return foliage;
}

auto foliage_brush_service::query(entt::handle foliage, const math::vec3& centre, float radius, size_t limit, foliage_query_shape shape)
    -> std::vector<foliage_world_instance>
{
    std::vector<foliage_world_instance> found;
    if(!foliage || !foliage.all_of<foliage_component>())
    {
        return found;
    }
    const auto store = foliage.get<foliage_component>().get_store().try_get();
    if(!store || asset_handle<foliage_store>::is_empty(store))
    {
        return found;
    }
    const math::mat4 world = get_foliage_world(foliage);
    const math::vec3 centre_local = math::vec3(glm::inverse(world) * math::vec4(centre, 1.0f));
    const float local_radius = radius < 0.0f ? -1.0f : radius / get_foliage_world_min_scale(world);
    const auto is_inside = [&](const math::vec3& position)
    {
        if(radius < 0.0f)
        {
            return true;
        }
        return shape == foliage_query_shape::column ? is_within_column(position, centre, radius)
                                                    : math::length2(position - centre) <= radius * radius;
    };
    for(const size_t index : foliage_cells_near(*store, centre_local, local_radius))
    {
        for(const auto& plant : store->decode_cell(index))
        {
            if(found.size() >= limit)
            {
                return found;
            }
            const math::vec3 position = math::vec3(world * math::vec4(plant.position, 1.0f));
            if(is_inside(position))
            {
                found.push_back(foliage_to_world(world, plant));
            }
        }
    }
    return found;
}

auto foliage_brush_service::get_stats(rtti::context& ctx, entt::handle foliage) -> foliage_component_stats
{
    foliage_component_stats stats;
    if(!foliage || !foliage.all_of<foliage_component>())
    {
        return stats;
    }
    const auto& component = foliage.get<foliage_component>();
    stats.per_type.assign(component.get_types().size(), 0u);
    const auto store = ctx.get_cached<foliage_system>().find_store(component.get_store());
    if(!store)
    {
        return stats;
    }
    stats.cell_size = store->get_cell_size();
    stats.cells = store->get_cells().size();
    for(const auto& cell : store->get_cells())
    {
        stats.instances += cell.instances.size();
        stats.used_cells += cell.instances.empty() ? 0u : 1u;
        for(const auto& instance : cell.instances)
        {
            if(instance.type >= stats.per_type.size())
            {
                stats.per_type.resize(instance.type + 1u, 0u);
            }
            ++stats.per_type[instance.type];
        }
    }
    if(const auto* gpu = ctx.get_cached<foliage_system>().find_gpu_store(component.get_store().uid()))
    {
        stats.gpu_bytes = gpu->get_gpu_bytes();
        stats.uploaded_cells = gpu->get_uploaded_cells();
    }
    return stats;
}

} // namespace unravel
