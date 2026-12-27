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
#include <engine/events.h>
#include <engine/foliage/ecs/components/foliage_component.h>
#include <engine/foliage/ecs/systems/foliage_system.h>
#include <engine/foliage/foliage_culling.h>
#include <engine/foliage/foliage_gpu_store.h>
#include <engine/foliage/foliage_renderer.h>
#include <engine/foliage/foliage_scatter.h>
#include <engine/foliage/foliage_type.h>
#include <engine/meta/foliage/foliage_type.hpp>
#include <engine/play_mode.h>
#include <engine/rendering/camera.h>
#include <engine/rendering/ecs/components/camera_component.h>
#include <engine/rendering/pipeline/pipeline.h>
#include <engine/rendering/ecs/components/model_component.h>
#include <engine/rendering/mesh.h>
#include <engine/terrain/ecs/components/terrain_component.h>
#include <engine/terrain/terrain_data.h>
#include <engine/threading/threader.h>

#include <concurrency/parallel.h>
#include <editor/imgui/integration/imgui.h>
#include <filesystem/filesystem.h>
#include <logging/logging.h>

#include <entt/entity/registry.hpp>

#include <algorithm>
#include <chrono>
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

/// The least distance a paint dab keeps between plants of a type whose Min Spacing is @p min_spacing, painting at
/// @p density: the Min Spacing up to a density of 1, and closer by the density's square root above it, so the plants
/// keep as much room each as the denser paint leaves them.
auto get_paint_spacing(float min_spacing, float density) -> float
{
    return std::max(min_spacing, 0.0f) / std::sqrt(std::max(density, 1.0f));
}

/// @p component's palette with the type of every Generated rule in it, added at its end where missing.
auto get_palette_with_rule_types(const foliage_component& component) -> std::vector<asset_handle<foliage_type>>
{
    return make_foliage_scatter_palette(component.get_placement_rules(), foliage_placement_mode::generated, component.get_types());
}

/// The scatter sources of a component's Generated rules, and whether every rule's type was loaded for them.
struct generated_sources
{
    std::vector<foliage_scatter_source> sources;
    bool has_every_type = true;
};

/// The scatter sources of @p component's Generated rules over @p terrain, their types indexed in @p palette. With
/// @p loads, the rules' types load now (an editor action) and a type that does not load has the defaults, as Generate
/// grows it; without, a type not loaded yet leaves has_every_type false.
auto make_generated_rule_sources(const foliage_component& component,
                                 const terrain_component& terrain,
                                 const std::vector<asset_handle<foliage_type>>& palette,
                                 bool loads) -> generated_sources
{
    generated_sources made;
    // The loads are held until the sources are made.
    std::vector<std::shared_ptr<foliage_type>> held;
    const auto resolve = [&held, &made, loads](const asset_handle<foliage_type>& handle) -> const foliage_type*
    {
        auto type = !handle ? nullptr : loads ? handle.get() : handle.try_get();
        if(!type || asset_handle<foliage_type>::is_empty(type))
        {
            made.has_every_type = made.has_every_type && loads;
            return nullptr;
        }
        held.push_back(type);
        return type.get();
    };
    made.sources = make_foliage_scatter_sources(component.get_placement_rules(),
                                                foliage_placement_mode::generated,
                                                resolve,
                                                palette,
                                                terrain.get_layers().size());
    return made;
}

/// Where @p terrain lies in @p component: terrain to component.
auto get_terrain_to_component(const foliage_component& component, const terrain_component& terrain) -> math::mat4
{
    return glm::inverse(get_foliage_component_world(component)) * terrain.get_terrain_to_world();
}

/// What a Generate of a component records: the fingerprint of what it grows from, and where the terrain lies in it.
struct generated_fingerprint
{
    uint64_t key = 0;
    math::mat4 placement{1.0f};
};

/// What a Generate of @p component would record now, from the bake its terrain names: nothing for a component without
/// Generated rules. None without a terrain, or while a rule's type is not loaded (without @p loads).
auto get_generated_fingerprint(const foliage_component& component, bool loads) -> hpp::optional<generated_fingerprint>
{
    const auto* terrain = find_foliage_terrain(component);
    if(terrain == nullptr)
    {
        return {};
    }
    const auto palette = get_palette_with_rule_types(component);
    const auto made = make_generated_rule_sources(component, *terrain, palette, loads);
    if(!made.has_every_type)
    {
        return {};
    }
    if(!component.has_placement_rules(foliage_placement_mode::generated))
    {
        return generated_fingerprint{};
    }
    return generated_fingerprint{get_foliage_generated_key(made.sources, palette, terrain->get_bake_key()),
                                 get_terrain_to_component(component, *terrain)};
}

/// Hands a background Generate's job back to the main thread when it goes out of scope.
template<typename Job>
struct generate_hand_back
{
    std::shared_ptr<Job>& job;
    moodycamel::ConcurrentQueue<std::shared_ptr<Job>>& grown;

    ~generate_hand_back()
    {
        grown.enqueue(std::move(job));
    }
};

/// The scene of the editor that holds @p foliage: the open one or the prefab being edited; null for another.
auto find_generate_scene(rtti::context& ctx, entt::handle foliage) -> const scene*
{
    auto& em = ctx.get_cached<editing_manager>();
    for(const scene* scn : {&ctx.get_cached<ecs>().get_scene(), &em.prefab_scene})
    {
        if(foliage && scn->registry && scn->registry.get() == foliage.registry())
        {
            return scn;
        }
    }
    return nullptr;
}

/// The entity of @p owner, found again in its scene; none when the scene holds it no longer.
auto find_generate_owner(const foliage_generate_owner& owner) -> entt::handle
{
    return owner.in != nullptr && owner.in->registry ? find_entity_by_uuid(*owner.in->registry, owner.id) : entt::handle{};
}

/// The id of @p entity; nil without one.
auto get_entity_id(entt::handle entity) -> hpp::uuid
{
    const auto* id = entity ? entity.try_get<id_component>() : nullptr;
    return id != nullptr ? id->id : hpp::uuid{};
}

/// @p text without the period it may end with, to go inside a sentence.
auto without_final_period(std::string text) -> std::string
{
    while(!text.empty() && (text.back() == '.' || text.back() == ' '))
    {
        text.pop_back();
    }
    return text;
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

/// The store of @p component as its plants are drawn (foliage_system::find_store): while its file loads again, the one
/// loaded before. Null without one.
auto get_drawn_foliage_store(const foliage_component& component) -> std::shared_ptr<const foliage_store>
{
    auto& ctx = engine::context();
    return ctx.has<foliage_system>() ? ctx.get_cached<foliage_system>().find_store(component.get_store()) : nullptr;
}

/// The index of plant @p id in cell @p cell of @p store, looked for at @p hint first; none when the cell does not hold it.
auto find_plant_in_cell(const foliage_store& store, size_t cell, uint32_t id, size_t hint) -> hpp::optional<size_t>
{
    if(cell >= store.get_cells().size())
    {
        return {};
    }
    const auto& instances = store.get_cells()[cell].instances;
    if(hint < instances.size() && instances[hint].id == id)
    {
        return hint;
    }
    for(size_t index = 0; index < instances.size(); ++index)
    {
        if(instances[index].id == id)
        {
            return index;
        }
    }
    return {};
}

/// Where plant @p id lies in @p store: its cell and its index there; none when the store does not hold it.
auto find_plant_in_store(const foliage_store& store, uint32_t id) -> hpp::optional<std::pair<size_t, size_t>>
{
    for(size_t cell = 0; cell < store.get_cells().size(); ++cell)
    {
        if(const auto index = find_plant_in_cell(store, cell, id, 0))
        {
            return std::make_pair(cell, *index);
        }
    }
    return {};
}

/// Whether world plants @p a and @p b turn alike as far as a store can tell: their up axes and their turns about them
/// within half the steps a store keeps them to (FOLIAGE_UP_STEP, FOLIAGE_YAW_STEP).
auto is_same_foliage_turn(const foliage_world_instance& a, const foliage_world_instance& b) -> bool
{
    const float yaw = std::remainder(a.yaw - b.yaw, math::two_pi<float>());
    return math::length(math::normalize(a.up) - math::normalize(b.up)) < FOLIAGE_UP_STEP * 0.5f && std::abs(yaw) < FOLIAGE_YAW_STEP * 0.5f;
}

auto foliage_entity_id_text(entt::handle entity) -> std::string
{
    const auto* id = entity.try_get<id_component>();
    return id != nullptr ? hpp::to_string(id->id) : std::string{};
}

/// A hash of every cell of @p store and of its record (foliage_store_record): what tells two contents of a store
/// apart.
auto foliage_store_content_hash(const foliage_store& store) -> uint64_t
{
    uint64_t hash = 0xcbf29ce484222325ull ^ store.get_cells().size();
    for(size_t c = 0; c < store.get_cells().size(); ++c)
    {
        hash = (hash ^ store.get_cell_hash(c)) * 0x100000001b3ull;
    }
    const auto& erased = store.get_erased_generated();
    if(!erased.empty())
    {
        hash = foliage_mix_key(hash, erased.data(), erased.size() * sizeof(uint32_t));
    }
    const uint64_t key = store.get_generated_key();
    hash = foliage_mix_key(hash, &key, sizeof(key));
    const auto& placement = store.get_generated_placement();
    return foliage_mix_key(hash, &placement, sizeof(placement));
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
    ctx.get_cached<events>().on_frame_update.connect(sentinel_, this, &foliage_brush_service::on_frame_update);
    return true;
}

auto foliage_brush_service::deinit(rtti::context& ctx) -> bool
{
    APPLOG_TRACE("{}::{}", hpp::type_name_str(*this), __func__);
    changes_.clear();
    // Shutting down, waiting for no worker: the Generates still growing stop at their next row, and the ones not back
    // yet are kept until the process ends, so no terrain they read is let go on a worker after the renderer.
    cancel_->store(true);
    std::shared_ptr<generate_job> job;
    while(grown_->try_dequeue(job))
    {
        in_flight_.erase(std::remove(in_flight_.begin(), in_flight_.end(), job), in_flight_.end());
        job.reset();
    }
    if(!in_flight_.empty())
    {
        static auto* kept_to_exit = new std::vector<std::shared_ptr<generate_job>>();
        kept_to_exit->insert(kept_to_exit->end(), in_flight_.begin(), in_flight_.end());
        in_flight_.clear();
    }
    generating_.clear();
    generate_problems_.clear();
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
        stroke_record_before_ = foliage_store_record::read(*store);
        changes_.clear();
        stroke_edits_plants_ = false;
        stroke_moved_plants_.clear();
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
        if(stroke_object_)
        {
            foliage_store_record::read(*stroke_object_).apply(*store);
        }
        stroke_object_ = store;
    }
    return store;
}

void foliage_brush_service::refit_moved_cells(foliage_store& store)
{
    if(stroke_moved_plants_.empty())
    {
        return;
    }
    std::vector<std::pair<int32_t, int32_t>> emptied;
    for(const auto& [place, change] : changes_)
    {
        const int index = store.find_cell(place.first, place.second);
        const auto now = index >= 0 ? store.decode_cell(size_t(index)) : std::vector<foliage_placement>{};
        std::vector<foliage_placement> plants;
        plants.reserve(now.size());
        for(const auto& plant : change.before)
        {
            if(stroke_moved_plants_.count(plant.id) == 0)
            {
                plants.push_back(plant);
            }
        }
        for(const auto& plant : now)
        {
            if(stroke_moved_plants_.count(plant.id) != 0)
            {
                plants.push_back(plant);
            }
        }
        if(index >= 0 || !plants.empty())
        {
            store.set_cell(place.first, place.second, plants);
        }
        if(plants.empty())
        {
            emptied.push_back(place);
        }
    }
    // A cell the moves left empty (the one a lone plant left, one a drag only passed through) goes, and the other cells
    // keep their places; the edit's undo makes it again.
    for(const auto& [x, z] : emptied)
    {
        store.remove_cell_if_empty(x, z);
    }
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
    const math::mat4 world = get_foliage_component_world(foliage.get<foliage_component>());
    const math::mat4 inverse = glm::inverse(world);
    const float min_scale = get_foliage_world_min_scale(world);
    const math::vec3 centre_local = math::vec3(inverse * math::vec4(point, 1.0f));
    const float radius = std::max(brush.radius, 0.01f);
    const float density = std::clamp(brush.density, 0.0f, FOLIAGE_BRUSH_MAX_DENSITY);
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
        const float spacing = get_paint_spacing(type->min_spacing, density);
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
                inside += is_within_foliage_column(at, point, radius) ? 1u : 0u;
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
        const auto target = int(std::lround(std::max(type->density, 0.0f) * density * area / 100.0f));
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
            const auto ground_at = [&](const math::vec2& at) -> hpp::optional<float>
            {
                math::vec3 point;
                math::vec3 rim_normal;
                if(!find_ground(registry, math::vec3(at.x, ground.y, at.y), point, rim_normal))
                {
                    return {};
                }
                return point.y;
            };
            const auto depth = get_foliage_sink(type->sink, type->base_radius, item.scale, ground, item.up, normal, ground_at);
            if(!depth)
            {
                continue;
            }
            item.position = ground - item.up * *depth;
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
    const math::mat4 world = get_foliage_component_world(foliage.get<foliage_component>());
    const math::mat4 inverse = glm::inverse(world);
    const math::vec3 centre = math::vec3(inverse * math::vec4(point, 1.0f));
    const float radius = std::max(brush.radius, 0.0f);
    // The cells the world column can reach, however the component is scaled; each plant is tested in world space.
    const float local_radius = radius / get_foliage_world_min_scale(world);
    // Erasing changes only cells the store holds.
    std::vector<std::pair<int32_t, int32_t>> touched;
    for(const size_t index : foliage_cells_near(store, centre, local_radius))
    {
        touched.emplace_back(store.get_cells()[index].x, store.get_cells()[index].z);
    }
    remember(store, touched);
    std::vector<foliage_placement> removed;
    store.remove(centre,
                 local_radius,
                 [&](const foliage_placement& plant)
                 {
                     if(chosen_only && std::find(brush.types.begin(), brush.types.end(), plant.type) == brush.types.end())
                     {
                         return false;
                     }
                     return is_within_foliage_column(math::vec3(world * math::vec4(plant.position, 1.0f)), point, radius);
                 },
                 &removed);
    store.add_erased_generated(removed);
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
    auto store_record_before = std::move(stroke_record_before_);
    auto store_record_after = stroke_object_ ? foliage_store_record::read(*stroke_object_) : store_record_before;
    const bool changes_record = store_record_after != store_record_before;
    // The object the stroke edited holds its cells as it left them, even when the file was read again since: the
    // step then puts them into the object read.
    const auto edited = std::move(stroke_object_);
    stroke_entity_ = {};
    stroke_store_ = {};
    stroke_object_.reset();
    stroke_made_store_ = false;
    stroke_changes_types_ = false;
    stroke_types_before_.clear();
    stroke_record_before_ = {};
    if(edited)
    {
        refit_moved_cells(*edited);
        record_after(*edited);
    }
    stroke_edits_plants_ = false;
    stroke_moved_plants_.clear();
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
        // Every field: a plant moved, turned or scaled in place keeps its id, and is a change all the same.
        if(cell.before != cell.after)
        {
            changes->push_back({place.first, place.second, std::move(cell.before), std::move(cell.after)});
        }
    }
    changes_.clear();
    if((changes->empty() && !made_store && !changes_types && !changes_record) || !handle)
    {
        return;
    }
    // Puts each touched cell back to its plants before or after the stroke and writes the store; a store the stroke
    // made goes off the component before it and comes back after it, and so do a palette it changed and the store's
    // record (the generated plants it erased, what a Generate grew).
    using record_pair = std::pair<foliage_store_record, foliage_store_record>;
    auto records = std::make_shared<const record_pair>(std::move(store_record_before), std::move(store_record_after));
    const auto set_side = [this,
                           handle,
                           entity,
                           made_store,
                           changes_types,
                           types_before,
                           types_after,
                           changes_record,
                           records,
                           changes = std::shared_ptr<const std::vector<change>>(changes)](bool use_after)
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
            if(changes_record)
            {
                (use_after ? records->second : records->first).apply(*store);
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
    const math::mat4 world = get_foliage_component_world(foliage.get<foliage_component>());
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
    return generate_rules(ctx, foliage, false, error);
}

auto foliage_brush_service::restore_erased(rtti::context& ctx, entt::handle foliage, std::string* error) -> size_t
{
    return generate_rules(ctx, foliage, true, error);
}

/// What a Generate grows from, gathered on the main thread, and the plants it grew (component space).
struct foliage_brush_service::generate_job
{
    /// The component's entity, by id in its scene, for a background Generate: it is found again there, as an undo or
    /// play may have made it anew.
    foliage_generate_owner owner;
    /// The store the component had: the plants go to it alone.
    asset_handle<foliage_store> store;
    bool restores = false;
    /// The component's palette when it started: the grown plants name types by their place in it.
    std::vector<asset_handle<foliage_type>> start_types;
    std::vector<asset_handle<foliage_type>> palette;
    std::vector<foliage_scatter_source> sources;
    /// Held until the job is back on the main thread, which lets it go: it owns the terrain's GPU copy.
    std::shared_ptr<const terrain_data> terrain;
    math::mat4 terrain_to_world{1.0f};
    math::mat4 world{1.0f};
    /// What the store records of this Generate: none for a component without Generated rules.
    bool has_rules = false;
    uint64_t key = 0;
    math::mat4 placement{1.0f};
    std::vector<foliage_placement> grown;
    /// Why it grew none: the rules would place too many plants.
    std::string error;
    double seconds = 0.0;
};

void foliage_brush_service::grow_generate(generate_job& job, const std::atomic<bool>* cancel)
{
    const auto started = std::chrono::steady_clock::now();
    const double estimate = estimate_foliage_scatter_count(*job.terrain, job.sources);
    if(estimate > FOLIAGE_MAX_GENERATED_PLANTS)
    {
        job.error = fmt::format("The Generated rules would place about {:.0f} plants over the ground their layers cover, and one "
                                "Generate places {:.0f} at most. Lower their Density, or choose Layers that cover less of the "
                                "terrain.",
                                estimate,
                                FOLIAGE_MAX_GENERATED_PLANTS);
        return;
    }
    const auto plants = generate_foliage_scatter(*job.terrain, job.sources, cancel);
    if(cancel != nullptr && cancel->load())
    {
        job.error = "The plants were not grown: the editor closed.";
        return;
    }
    job.grown.reserve(plants.size());
    for(const auto& plant : plants)
    {
        foliage_world_instance item;
        item.type = plant.type;
        item.position = math::vec3(job.terrain_to_world * math::vec4(plant.position, 1.0f));
        item.up = plant.up;
        item.yaw = plant.yaw;
        item.scale = plant.scale;
        // The generator's ids: generating the same rules again gives every plant the id it had.
        item.id = plant.id;
        job.grown.push_back(foliage_to_local(job.world, item));
        job.grown.back().flags = foliage_flag_generated;
    }
    job.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
}

auto foliage_brush_service::generate_rules(rtti::context& ctx, entt::handle foliage, bool restores, std::string* error)
    -> size_t
{
    std::string problem;
    size_t placed = 0;
    if(const auto job = prepare_generate(ctx, foliage, restores, &problem))
    {
        grow_generate(*job, nullptr);
        placed = apply_generate(ctx, foliage, *job, &problem);
    }
    remember_generate_problem(foliage, problem);
    if(error != nullptr)
    {
        *error = std::move(problem);
    }
    return placed;
}

auto foliage_brush_service::generate_in_background(rtti::context& ctx, entt::handle foliage, bool restores)
    -> foliage_generate_result
{
    foliage_generate_result result;
    // A background Generate finds its entity again by id in its scene: one without either grows in the foreground.
    const auto* scn = find_generate_scene(ctx, foliage);
    if(foliage && (!foliage.all_of<id_component>() || scn == nullptr))
    {
        result.placed = generate_rules(ctx, foliage, restores, &result.problem);
        return result;
    }
    auto job = prepare_generate(ctx, foliage, restores, &result.problem);
    // The plants grow on the bake the terrain holds: a new one not in place yet would make them stale when they land.
    const auto* terrain = job ? find_foliage_terrain(foliage.get<foliage_component>()) : nullptr;
    if(terrain != nullptr && terrain->get_data()->key != terrain->get_bake_key())
    {
        job.reset();
        result.problem = "The terrain's new bake is not in place yet: Generate again in a moment.";
    }
    remember_generate_problem(foliage, result.problem);
    if(!job)
    {
        return result;
    }
    job->owner = {scn, foliage.get<id_component>().id};
    // Held here too until it is back: the last reference to its terrain then goes on the main thread. Recorded once the
    // pool took it; it comes back on the main thread, so not before this returns.
    const auto held = job;
    ctx.get_cached<threader>().pool->schedule(tpp::job_desc{"Foliage Generate", ""},
                                             [job = std::move(job), grown = grown_, cancel = cancel_]() mutable
                                             {
                                                 APP_SCOPE_PERF("Foliage/Generate");
                                                 const poolstl::background_scope background;
                                                 // However the grow ends, the job goes back whole: this thread keeps no
                                                 // reference to the terrain, and the main thread sees it done.
                                                 const generate_hand_back<generate_job> hand_back{job, *grown};
                                                 try
                                                 {
                                                     grow_generate(*job, cancel.get());
                                                 }
                                                 catch(const std::exception& failure)
                                                 {
                                                     job->grown.clear();
                                                     job->error = "The plants could not be grown: " +
                                                                  without_final_period(failure.what()) + ".";
                                                 }
                                                 catch(...)
                                                 {
                                                     job->grown.clear();
                                                     job->error = "The plants could not be grown.";
                                                 }
                                             });
    in_flight_.push_back(held);
    generating_.push_back(held->owner);
    result.is_growing = true;
    return result;
}

void foliage_brush_service::remember_generate_problem(entt::handle foliage, const std::string& problem)
{
    if(!foliage)
    {
        return;
    }
    const auto key = get_entity_id(foliage);
    if(problem.empty())
    {
        generate_problems_.erase(key);
    }
    else
    {
        generate_problems_[key] = problem;
    }
}

auto foliage_brush_service::get_generate_problem(entt::handle foliage) const -> std::string
{
    if(!foliage)
    {
        return {};
    }
    const auto found = generate_problems_.find(get_entity_id(foliage));
    return found != generate_problems_.end() ? found->second : std::string{};
}

auto foliage_brush_service::is_generating(entt::handle foliage) const -> bool
{
    const auto* id = foliage ? foliage.try_get<id_component>() : nullptr;
    return id != nullptr && std::any_of(generating_.begin(),
                                        generating_.end(),
                                        [&](const foliage_generate_owner& owner)
                                        {
                                            return owner.id == id->id && owner.in != nullptr && owner.in->registry &&
                                                   owner.in->registry.get() == foliage.registry();
                                        });
}

void foliage_brush_service::on_frame_update(rtti::context& ctx, const frame_times& /*times*/)
{
    // A stroke still open with no button held was let go where the Scene view did not see it: it ends here.
    if(in_stroke_ && ImGui::GetCurrentContext() != nullptr && !ImGui::IsMouseDown(ImGuiMouseButton_Left))
    {
        end_stroke(ctx);
    }
    // The grown plants wait while the game plays, and while a stroke is painted: it stays one undo step.
    const bool is_playing = ctx.has<play_mode>() && ctx.get_cached<play_mode>().is_active();
    if(is_playing || in_stroke_)
    {
        return;
    }
    std::shared_ptr<generate_job> job;
    while(grown_->try_dequeue(job))
    {
        generating_.erase(std::remove(generating_.begin(), generating_.end(), job->owner), generating_.end());
        in_flight_.erase(std::remove(in_flight_.begin(), in_flight_.end(), job), in_flight_.end());
        const auto foliage = find_generate_owner(job->owner);
        std::string problem = get_landing_problem(foliage, *job);
        const size_t placed = problem.empty() ? apply_generate(ctx, foliage, *job, &problem) : 0;
        if(!problem.empty())
        {
            APPLOG_WARNING("{}", problem);
        }
        else
        {
            APPLOG_INFO("Generated {} plants for {} in {:.2f} s.",
                        placed,
                        foliage.get<foliage_component>().get_store().id(),
                        job->seconds);
        }
        remember_generate_problem(foliage, problem);
        job.reset();
    }
}

auto foliage_brush_service::get_landing_problem(entt::handle foliage, const generate_job& job) -> std::string
{
    // A job's own failure and a component that is gone are apply_generate's to tell.
    const bool is_changed = job.error.empty() && foliage && foliage.all_of<foliage_component>() && !is_same_generate_target(foliage, job);
    return is_changed ? "The generated plants were dropped: the Foliage component, its rules, their types or its terrain "
                        "changed while they grew. Generate again."
                      : std::string{};
}

auto foliage_brush_service::is_same_generate_target(entt::handle foliage, const generate_job& job) -> bool
{
    if(!foliage || !foliage.all_of<foliage_component>())
    {
        return false;
    }
    // A component without a store when the plants started may have one now: a stroke made it, and they go to it.
    const auto& component = foliage.get<foliage_component>();
    const bool is_same_store = !job.store || component.get_store().uid() == job.store.uid();
    if(!is_same_store || !is_same_palette(component.get_types(), job.start_types) ||
       !is_same_foliage_placement(get_foliage_component_world(component), job.world))
    {
        return false;
    }
    // The types as prepare_generate read them: loaded then, a type that does not load grows with the defaults.
    const auto now = get_generated_fingerprint(component, true);
    return now && now->key == job.key && is_same_foliage_placement(now->placement, job.placement);
}

auto foliage_brush_service::prepare_generate(rtti::context& ctx, entt::handle foliage, bool restores, std::string* error)
    -> std::shared_ptr<generate_job>
{
    const auto fail = [error](std::string reason) -> std::shared_ptr<generate_job>
    {
        if(error != nullptr)
        {
            *error = std::move(reason);
        }
        return nullptr;
    };
    if(ctx.has<play_mode>() && ctx.get_cached<play_mode>().is_active())
    {
        return fail("Foliage rules generate in edit mode: stop play first.");
    }
    if(!foliage || !foliage.all_of<foliage_component>())
    {
        return fail("The entity has no Foliage component.");
    }
    if(is_generating(foliage))
    {
        return fail("This component's plants are being generated: they appear once they have grown.");
    }
    const auto& component = foliage.get<foliage_component>();
    const auto* terrain = find_foliage_terrain(component);
    if(terrain == nullptr || !terrain->get_data())
    {
        return fail("Placement rules grow on the Terrain of the Foliage component's entity or of a parent of it. None of "
                    "them has one, or its terrain is not baked yet.");
    }
    auto job = std::make_shared<generate_job>();
    job->start_types = component.get_types();
    job->palette = get_palette_with_rule_types(component);
    job->sources = make_generated_rule_sources(component, *terrain, job->palette, true).sources;
    job->store = component.get_store();
    job->restores = restores;
    job->terrain = terrain->get_data();
    job->terrain_to_world = terrain->get_terrain_to_world();
    job->world = get_foliage_component_world(component);
    // A component without Generated rules keeps no record: there is nothing to tell its plants from. The key is the
    // one of the bake the plants grow on: a bake just finished may not be the one the terrain holds yet.
    job->has_rules = component.has_placement_rules(foliage_placement_mode::generated);
    job->key = job->has_rules ? get_foliage_generated_key(job->sources, job->palette, job->terrain->key) : 0;
    job->placement = job->has_rules ? get_terrain_to_component(component, *terrain) : math::mat4(1.0f);
    return job;
}

auto foliage_brush_service::apply_generate(rtti::context& ctx, entt::handle foliage, const generate_job& job, std::string* error)
    -> size_t
{
    const auto fail = [error](std::string reason) -> size_t
    {
        if(error != nullptr)
        {
            *error = std::move(reason);
        }
        return 0;
    };
    if(!job.error.empty())
    {
        return fail(job.error);
    }
    if(!foliage || !foliage.all_of<foliage_component>())
    {
        return fail("The generated plants were dropped: their Foliage component is gone.");
    }
    end_stroke(ctx);
    auto store = begin(ctx, foliage, error);
    if(!store)
    {
        in_stroke_ = false;
        return 0;
    }
    auto& component = foliage.get<foliage_component>();
    stroke_name_ = job.restores ? "Foliage Restore Erased" : "Foliage Generate";
    if(job.restores)
    {
        store->set_erased_generated({});
    }
    store->set_generated_key(job.key);
    store->set_generated_placement(job.placement);
    if(!is_same_palette(job.palette, component.get_types()))
    {
        stroke_changes_types_ = true;
        stroke_types_before_ = component.get_types();
        component.set_types(job.palette);
    }
    // The cells of the plants generated before, and of the new ones, are remembered before either changes.
    remember(*store, store->get_replaced_generated_cells(job.grown));
    const size_t placed = store->replace_generated(job.grown);
    end_stroke(ctx);
    return placed;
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
    store->add_erased_generated(removed);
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
 * @brief The palette entry of @p types that draws @p source's mesh with its materials and LOD Screen Sizes: an entry
 * drawing them already, else a type beside the mesh (found from an earlier conversion, or made), added to @p types. -1
 * when none can be made.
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
        return type && type->mesh_asset.uid() == mesh_handle.uid() &&
               foliage_same_materials(type->materials, materials) &&
               type->lod_screen_sizes == source.get_lod_screen_sizes();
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
        // The type draws as the models did: their materials, their LOD and Cull Screen Sizes and their shadows.
        auto type = type_handle.get();
        type->materials = materials;
        type->lod_screen_sizes = source.get_lod_screen_sizes();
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
    const math::mat4 world = get_foliage_component_world(foliage.get<foliage_component>());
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
    if(!foliage || !foliage.all_of<foliage_component>())
    {
        return {};
    }
    const auto& component = foliage.get<foliage_component>();
    const auto store = engine::context().get_cached<foliage_system>().find_store(component.get_store());
    if(!store)
    {
        return {};
    }
    foliage_query_params params;
    params.centre = centre;
    params.radius = radius;
    params.limit = limit;
    params.shape = shape;
    return query_foliage(*store, get_foliage_component_world(component), params);
}

auto get_foliage_palette_name(const foliage_component& foliage, size_t index) -> std::string
{
    const auto& types = foliage.get_types();
    if(index >= types.size() || !types[index])
    {
        return "Type " + std::to_string(index);
    }
    return fs::path(types[index].id()).stem().string();
}

auto get_foliage_palette_mesh(const foliage_component& foliage, size_t index) -> std::shared_ptr<mesh>
{
    const auto& types = foliage.get_types();
    const auto type = index < types.size() && types[index] ? types[index].try_get() : nullptr;
    if(!type || asset_handle<foliage_type>::is_empty(type) || !type->mesh_asset)
    {
        return {};
    }
    auto shape = type->mesh_asset.try_get();
    return shape && !asset_handle<mesh>::is_empty(shape) ? shape : nullptr;
}

auto foliage_brush_service::pick_plant(rtti::context& ctx, entt::handle foliage, const scene_ray& ray, const camera_component& view)
    -> hpp::optional<foliage_plant_hit>
{
    const bool is_drawn = foliage && foliage.all_of<foliage_component, active_component>() &&
                          rendering::pipeline::is_on_rendered_layer(*foliage.registry(), foliage.entity(), view.get_render_mask());
    if(!is_drawn || !ctx.has<foliage_system>())
    {
        return {};
    }
    const auto& component = foliage.get<foliage_component>();
    const auto store = get_drawn_foliage_store(component);
    if(!store)
    {
        return {};
    }
    // The plants as the view draws them: one it does not draw is not picked.
    foliage_select_input drawn;
    std::vector<foliage_type_draw> draws;
    if(!ctx.get_cached<foliage_system>().prepare_select_input(component, drawn, draws))
    {
        return {};
    }
    foliage_ray_params params;
    params.origin = ray.origin;
    params.direction = ray.direction;
    params.max_distance = ray.max_distance;
    params.density = drawn.density;
    params.hidden = drawn.hidden;
    // Each type's sphere that holds every level of it, and the submeshes its draw is made of (the slots with a material,
    // their parts that are not skinned): a part the draw leaves out is nothing to click. A type whose mesh has not loaded
    // is not picked.
    std::vector<std::vector<bool>> drawn_submeshes(draws.size());
    for(size_t index = 0; index < drawn.types.size() && index < draws.size(); ++index)
    {
        const auto& type = drawn.types[index];
        auto& sphere = params.spheres.emplace_back();
        const float radius = type.get_cull_radius();
        if(!type.is_drawn || !draws[index].mesh_ptr || !std::isfinite(radius) || !(radius > 0.0f))
        {
            continue;
        }
        // As the cull holds the plant: about its up axis, grown by how far the mesh's centre lies off it, as wide as
        // thinning draws the plants it keeps at most (it widens them about their own axis).
        const float off_axis = std::sqrt(type.center.x * type.center.x + type.center.z * type.center.z);
        sphere = {math::vec3(0.0f, type.center.y, 0.0f), (radius + off_axis) * type.lods.get_max_thinning_widening()};
        auto& mask = drawn_submeshes[index];
        mask.assign(draws[index].mesh_ptr->get_submeshes_count(), false);
        for_each_foliage_submesh(draws[index],
                                 0,
                                 [&mask](const material&, const void*, uint32_t submesh, const math::mat4&)
                                 {
                                     if(submesh < mask.size())
                                     {
                                         mask[submesh] = true;
                                     }
                                 });
    }
    const math::vec3 eye = view.get_camera().get_position();
    const float focal = get_foliage_projection_focal(view.get_camera().get_projection().get_matrix());
    // No farther along the ray than a plant the view draws can be: past its origin's distance from the eye and the
    // farthest any plant is drawn, every plant is out of the view's reach.
    const float reach = math::length(ray.origin - eye) + get_foliage_draw_reach(drawn, store->get_max_scale(), focal);
    params.max_distance = std::min(params.max_distance, reach);
    mesh_position_cache positions;
    hpp::optional<foliage_plant_hit> best;
    scene_ray within = ray;
    visit_foliage_ray(*store,
                      drawn.world,
                      params,
                      [&](const foliage_ray_candidate& candidate)
                      {
                          // Nearest entry first: a plant the ray enters past the nearest hit cannot be met nearer.
                          if(candidate.distance > within.max_distance)
                          {
                              return false;
                          }
                          const auto seen = view_foliage_plant(drawn, candidate.plant, eye, focal);
                          if(!seen.is_drawn)
                          {
                              return true;
                          }
                          const auto& draw = draws[candidate.plant.type];
                          const auto* nodes = draw.node_transforms != nullptr && !draw.node_transforms->empty() ? &draw.node_transforms->front() : nullptr;
                          const math::mat4 matrix = drawn.world * get_foliage_widened_matrix(candidate.plant, seen.widening);
                          const auto hit = raycast_mesh(*draw.mesh_ptr, matrix, within, positions, &drawn_submeshes[candidate.plant.type], nodes);
                          if(hit)
                          {
                              within.max_distance = hit->distance;
                              best = foliage_plant_hit{candidate.plant.id, hit->distance};
                          }
                          return true;
                      });
    return best;
}

auto foliage_brush_service::pick_visible_plant(rtti::context& ctx, scene& scn, entt::handle foliage, scene_ray ray, const camera_component& view)
    -> hpp::optional<foliage_plant_hit>
{
    // The plants first: a click that meets none reads no other surface. Then the nearest surface the view draws
    // before the plant met (one on a layer it leaves out hides no plant), and the plants before that surface.
    const auto hit = pick_plant(ctx, foliage, ray, view);
    if(!hit)
    {
        return {};
    }
    ray.max_distance = hit->distance;
    bool is_hidden = false;
    for(const auto& surface : raycast_scene_models(scn, ray))
    {
        if(surface.entity && rendering::pipeline::is_on_rendered_layer(*surface.entity.registry(), surface.entity.entity(), view.get_render_mask()))
        {
            ray.max_distance = surface.distance;
            is_hidden = true;
            break;
        }
    }
    // The plants of the other Foliage components in front hide it too.
    for(const auto entity : scn.registry->view<foliage_component, active_component>())
    {
        const auto other = scn.create_handle(entity);
        if(other == foliage)
        {
            continue;
        }
        if(const auto nearer = pick_plant(ctx, other, ray, view))
        {
            ray.max_distance = nearer->distance;
            is_hidden = true;
        }
    }
    return is_hidden ? pick_plant(ctx, foliage, ray, view) : hit;
}

auto foliage_brush_service::locate_plant(const foliage_store& store, uint32_t id) const -> hpp::optional<std::pair<size_t, size_t>>
{
    const bool is_same_plant = found_.store == &store && found_.id == id;
    if(is_same_plant && found_.revision == store.get_revision())
    {
        return found_.place;
    }
    // Where it was found last, then that cell: an edit elsewhere (a brush stroke beside a selected plant) changes the
    // revision without moving it, and the store is searched only when it did move.
    if(is_same_plant && found_.place)
    {
        if(const auto index = find_plant_in_cell(store, found_.place->first, id, found_.place->second))
        {
            found_.revision = store.get_revision();
            found_.place->second = *index;
            return found_.place;
        }
    }
    found_ = {&store, store.get_revision(), id, find_plant_in_store(store, id)};
    return found_.place;
}

auto foliage_brush_service::decode_plant(entt::handle foliage, uint32_t id) const -> hpp::optional<foliage_placement>
{
    if(id == 0 || !foliage || !foliage.all_of<foliage_component>())
    {
        return {};
    }
    const auto store = get_drawn_foliage_store(foliage.get<foliage_component>());
    if(!store)
    {
        return {};
    }
    const auto place = locate_plant(*store, id);
    if(!place)
    {
        return {};
    }
    const auto& cell = store->get_cells()[place->first];
    return store->decode(cell, cell.instances[place->second]);
}

auto foliage_brush_service::find_plant(entt::handle foliage, uint32_t id) const -> hpp::optional<foliage_world_instance>
{
    const auto plant = decode_plant(foliage, id);
    if(!plant)
    {
        return {};
    }
    return foliage_to_world(get_foliage_component_world(foliage.get<foliage_component>()), *plant);
}

auto foliage_brush_service::find_plant_matrix(rtti::context& ctx, entt::handle foliage, uint32_t id, const camera_component& view) const
    -> hpp::optional<math::mat4>
{
    const auto plant = decode_plant(foliage, id);
    if(!plant || !ctx.has<foliage_system>())
    {
        return {};
    }
    const auto& component = foliage.get<foliage_component>();
    foliage_select_input drawn;
    std::vector<foliage_type_draw> draws;
    ctx.get_cached<foliage_system>().prepare_select_input(component, drawn, draws);
    const auto& camera = view.get_camera();
    const auto seen = view_foliage_plant(drawn,
                                         *plant,
                                         camera.get_position(),
                                         get_foliage_projection_focal(camera.get_projection().get_matrix()));
    return drawn.world * get_foliage_widened_matrix(*plant, seen.widening);
}

auto foliage_brush_service::get_plant_flags(entt::handle foliage, uint32_t id) const -> uint16_t
{
    const auto plant = decode_plant(foliage, id);
    return plant ? plant->flags : uint16_t(0);
}

void foliage_brush_service::let_go_missing_plant(entt::handle foliage)
{
    if(!holds_plant_selection(foliage) || !foliage.all_of<foliage_component>())
    {
        return;
    }
    // A store still loading may hold the plant: the selection waits. One the component no longer names, or that failed
    // to load, does not; nor one that holds no such plant (an undo, a stroke or a Generate took it away), which is not
    // searched for again.
    const auto& component = foliage.get<foliage_component>();
    const auto& handle = component.get_store();
    const bool is_loading = handle && handle.is_valid() && !handle.try_get();
    if(get_drawn_foliage_store(component) == nullptr && is_loading)
    {
        return;
    }
    if(get_selected_plant(foliage) == 0)
    {
        select_plant(foliage, 0);
    }
}

void foliage_brush_service::select_plant(entt::handle foliage, uint32_t id)
{
    if(id == 0 && foliage != selected_foliage_)
    {
        return;
    }
    selected_foliage_ = id != 0 ? foliage : entt::handle{};
    selected_plant_ = id;
}

auto foliage_brush_service::get_selected_plant(entt::handle foliage) const -> uint32_t
{
    if(!foliage || foliage != selected_foliage_ || selected_plant_ == 0 || !foliage.all_of<foliage_component>())
    {
        return 0;
    }
    const auto store = get_drawn_foliage_store(foliage.get<foliage_component>());
    if(!store)
    {
        // Kept until the store has loaded: it may hold the plant.
        return 0;
    }
    return locate_plant(*store, selected_plant_) ? selected_plant_ : 0;
}

auto foliage_brush_service::begin_plant_edit(rtti::context& ctx, entt::handle foliage, std::string* error) -> bool
{
    if(ctx.has<play_mode>() && ctx.get_cached<play_mode>().is_active())
    {
        if(error != nullptr)
        {
            *error = "Plants are edited in edit mode: stop play first.";
        }
        return false;
    }
    end_stroke(ctx);
    if(!begin(ctx, foliage, error))
    {
        in_stroke_ = false;
        return false;
    }
    stroke_name_ = "Foliage Edit Plant";
    stroke_edits_plants_ = true;
    return true;
}

auto foliage_brush_service::move_plant(rtti::context& ctx,
                                       entt::handle foliage,
                                       uint32_t id,
                                       const foliage_world_instance& item,
                                       std::string* error) -> bool
{
    const auto fail = [error](std::string why)
    {
        if(error != nullptr)
        {
            *error = std::move(why);
        }
        return false;
    };
    auto store = is_editing_plants(foliage) ? begin(ctx, foliage, nullptr) : nullptr;
    if(!store)
    {
        return fail("No edit of the component's single plants is open.");
    }
    const auto place = locate_plant(*store, id);
    if(!place)
    {
        return fail(fmt::format("The component has no plant {}.", id));
    }
    // The cell it leaves is the one it is found in: a plant on a cell's far edge decodes onto the next cell's line.
    const auto& cell = store->get_cells()[place->first];
    const auto before = store->decode(cell, cell.instances[place->second]);
    const math::mat4 world = get_foliage_component_world(foliage.get<foliage_component>());
    auto after = foliage_to_local(world, item);
    if(!store->can_move_to(after))
    {
        return fail("A plant moves to a place, turn and scale that are finite numbers, its scale above 0, within about eight "
                    "million cells of the component's origin.");
    }
    // A world turn the plant has already keeps its own up axis and yaw: in an unevenly scaled component the turn does
    // not come back through the world as it was, and a move alone would lean the plant.
    if(is_same_foliage_turn(foliage_to_world(world, before), item))
    {
        after.up = before.up;
        after.yaw = before.yaw;
    }
    remember(*store, {{cell.x, cell.z}, store->get_cell_coords(after.position)});
    bool changed = false;
    const auto moved = store->move(place->first, place->second, after, &changed);
    if(!moved)
    {
        return fail(fmt::format("A plant moves no farther above or below the other plants of the cell it lands in than {:g} "
                                "cells' width.",
                                FOLIAGE_MOVE_HEIGHT_CELLS));
    }
    // Where it landed, so the next look for it (the selection's, every frame of a drag) is not a search.
    found_ = {store.get(), store->get_revision(), id, moved};
    // Only a move the store took counts: one below its steps leaves the cells as they are, and adds no undo step.
    if(changed)
    {
        stroke_moved_plants_.insert(id);
    }
    return true;
}

auto foliage_store_record::read(const foliage_store& store) -> foliage_store_record
{
    return {store.get_erased_generated(), store.get_generated_key(), store.get_generated_placement()};
}

void foliage_store_record::apply(foliage_store& store) const
{
    store.set_erased_generated(erased_generated);
    store.set_generated_key(generated_key);
    store.set_generated_placement(generated_placement);
}

auto foliage_brush_service::get_generated_state(entt::handle foliage, bool loads) -> foliage_generated_state
{
    if(!foliage || !foliage.all_of<foliage_component>())
    {
        return foliage_generated_state::unknown;
    }
    const auto& component = foliage.get<foliage_component>();
    const auto& handle = component.get_store();
    if(!handle)
    {
        return foliage_generated_state::unknown;
    }
    const auto store = loads ? handle.get() : handle.try_get();
    if(!store || asset_handle<foliage_store>::is_empty(store) || store->get_generated_key() == 0)
    {
        return foliage_generated_state::unknown;
    }
    // A component whose Generated rules were all removed records nothing: the plants the last Generate placed are stale.
    const auto now = get_generated_fingerprint(component, loads);
    if(!now)
    {
        return foliage_generated_state::unknown;
    }
    const bool is_same = now->key == store->get_generated_key() &&
                         is_same_foliage_placement(now->placement, store->get_generated_placement());
    return is_same ? foliage_generated_state::current : foliage_generated_state::stale;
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
    stats.erased_generated = store->get_erased_generated().size();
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
