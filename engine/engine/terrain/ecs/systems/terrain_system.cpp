#include "terrain_system.h"

#include <engine/ecs/ecs.h>
#include <engine/engine.h>
#include <engine/events.h>
#include <engine/physics/ecs/systems/physics_system.h>
#include <engine/profiler/profiler.h>
#include <engine/settings/settings.h>
#include <engine/terrain/ecs/components/terrain_component.h>
#include <engine/terrain/terrain_layers.h>
#include <engine/terrain/terrain_sun_shadow.h>

#include <graphics/graphics.h>

#include <engine/ecs/components/transform_component.h>
#include <engine/ecs/components/layer_component.h>

#define XXH_INLINE_ALL
#include <filesystem/xxhash.h>

#include <logging/logging.h>

#include <algorithm>
#include <cinttypes>
#include <limits>
#include <cstdio>

namespace unravel
{

namespace
{
/// The publishes kept alive: enough for the terrains of a few open scenes and an undo or two.
constexpr size_t RECENT_PUBLISHES = 8;
/// Render frames layer arrays live without anything asking for them.
constexpr uint32_t LAYER_ARRAYS_IDLE_FRAMES = 120;
/// Render frames a sun shadow map lives without anything updating it.
constexpr uint32_t SUN_SHADOW_IDLE_FRAMES = 120;

/// @p signature mixed with what of @p material the colliders read.
auto sign_physics_material(const physics_material& material, uint64_t signature) -> uint64_t
{
    const float values[5] = {material.restitution, material.friction, material.stiffness, material.damping, material.rolling_resistance};
    const uint32_t modes[2] = {uint32_t(material.restitution_combine), uint32_t(material.friction_combine)};
    signature = XXH3_64bits_withSeed(values, sizeof(values), signature);
    return XXH3_64bits_withSeed(modes, sizeof(modes), signature);
}

/// A hash of what colliders for @p terrain on @p layers are made from: a change of any of it makes them again. Never 0,
/// which stands for no colliders.
auto get_collider_signature(const physical_terrain& terrain, uint32_t layers) -> uint64_t
{
    const float origin[3] = {terrain.origin.x, terrain.origin.y, terrain.origin.z};
    uint64_t signature = XXH3_64bits(&terrain.data->key, sizeof(terrain.data->key));
    signature = XXH3_64bits_withSeed(origin, sizeof(origin), signature);
    signature = XXH3_64bits_withSeed(&layers, sizeof(layers), signature);
    signature = sign_physics_material(terrain.material, signature);
    for(const auto& material : terrain.layer_materials)
    {
        signature = sign_physics_material(material, signature);
    }
    return signature != 0 ? signature : 1;
}

/// Per layer of @p layers, its physics material, @p fallback for one without; empty when none has its own.
auto make_layer_materials(const std::vector<terrain_layer>& layers, const physics_material& fallback)
    -> std::vector<physics_material>
{
    const bool any_own = std::any_of(layers.begin(),
                                     layers.end(),
                                     [](const terrain_layer& layer)
                                     {
                                         return layer.physics.get() != nullptr;
                                     });
    if(!any_own)
    {
        return {};
    }
    std::vector<physics_material> materials;
    materials.reserve(layers.size());
    for(const auto& layer : layers)
    {
        const auto own = layer.physics.get();
        materials.push_back(own ? *own : fallback);
    }
    return materials;
}
} // namespace

auto terrain_system::find_terrain_near(entt::registry& registry, const math::vec3& at) -> const terrain_component*
{
    if(registry.storage<terrain_component>().empty())
    {
        return nullptr;
    }
    const terrain_component* chosen = nullptr;
    float nearest = std::numeric_limits<float>::max();
    registry.view<terrain_component, active_component>().each(
        [&](auto /*entity*/, auto&& terrain, auto&& /*active*/)
        {
            if(!terrain.get_data())
            {
                return;
            }
            const math::bbox bounds = terrain.get_world_bounds();
            const float dx = std::max({bounds.min.x - at.x, 0.0f, at.x - bounds.max.x});
            const float dz = std::max({bounds.min.z - at.z, 0.0f, at.z - bounds.max.z});
            const float distance = dx * dx + dz * dz;
            if(distance < nearest)
            {
                nearest = distance;
                chosen = &terrain;
            }
        });
    return chosen;
}

terrain_system::terrain_system() = default;

terrain_system::~terrain_system() = default;

auto terrain_system::init(rtti::context& ctx) -> bool
{
    auto& ev = ctx.get_cached<events>();
    // After the physics, which makes the world at 10; before it tears the world down at -10.
    ev.on_play_begin.connect(sentinel_, 5, this, &terrain_system::on_play_begin);
    ev.on_play_end.connect(sentinel_, -5, this, &terrain_system::on_play_end);
    return true;
}

auto terrain_system::deinit(rtti::context& ctx) -> bool
{
    (void)ctx;
    std::lock_guard<std::mutex> lock(mutex_);
    recent_.clear();
    known_.clear();
    unreadable_.clear();
    collider_signatures_.clear();
    layer_arrays_.clear();
    sun_shadows_.clear();
    return true;
}

void terrain_system::release_idle_layer_arrays()
{
    const uint32_t frame = gfx::get_render_frame();
    if(layer_arrays_.empty() || frame == layer_arrays_swept_frame_)
    {
        return;
    }
    layer_arrays_swept_frame_ = frame;
    for(auto it = layer_arrays_.begin(); it != layer_arrays_.end();)
    {
        it = frame - it->second.used_frame > LAYER_ARRAYS_IDLE_FRAMES ? layer_arrays_.erase(it) : std::next(it);
    }
}

void terrain_system::release_idle_sun_shadows()
{
    const uint32_t frame = gfx::get_render_frame();
    if(sun_shadows_.empty() || frame == sun_shadows_swept_frame_)
    {
        return;
    }
    sun_shadows_swept_frame_ = frame;
    const auto& ctx = engine::context();
    if(ctx.has<settings>() && ctx.get<settings>().graphics.terrain.get_sun_shadow_resolution() == 0)
    {
        sun_shadows_.clear();
        return;
    }
    for(auto it = sun_shadows_.begin(); it != sun_shadows_.end();)
    {
        it = frame - it->second->get_used_frame() > SUN_SHADOW_IDLE_FRAMES ? sun_shadows_.erase(it) : std::next(it);
    }
}

auto terrain_system::get_sun_shadow(const entt::registry& registry) -> terrain_sun_shadow&
{
    release_idle_sun_shadows();
    auto& entry = sun_shadows_[&registry];
    if(!entry)
    {
        entry = std::make_unique<terrain_sun_shadow>();
    }
    return *entry;
}

namespace
{
/// How often arrays drawing a stand-in for a texture still compiling look for its compiled file, in render frames.
constexpr uint32_t AWAITED_COMPILE_CHECK_FRAMES = 30;
} // namespace

auto terrain_system::get_layer_arrays(const std::vector<terrain_layer>& layers) -> std::shared_ptr<terrain_layer_arrays>
{
    release_idle_layer_arrays();
    const uint32_t frame = gfx::get_render_frame();
    auto& entry = layer_arrays_[terrain_layer_arrays::get_key(layers)];
    // Arrays made while a texture was still compiling are made again once it is compiled.
    const bool checks_compiles = entry.arrays && frame - entry.awaited_check_frame >= AWAITED_COMPILE_CHECK_FRAMES;
    if(checks_compiles && !entry.next)
    {
        entry.awaited_check_frame = frame;
        if(entry.arrays->has_awaited_compile_arrived())
        {
            entry.next = std::make_shared<terrain_layer_arrays>(layers);
        }
    }
    if(entry.next && entry.next->prepare())
    {
        entry.arrays = std::move(entry.next);
        entry.awaited_check_frame = frame;
    }
    if(!entry.arrays)
    {
        entry.arrays = std::make_shared<terrain_layer_arrays>(layers);
        entry.awaited_check_frame = frame;
    }
    entry.used_frame = frame;
    return entry.arrays;
}

auto terrain_system::get_bake_path(uint64_t key) -> fs::path
{
    char name[32] = {};
    std::snprintf(name, sizeof(name), "%016" PRIx64 ".tdata", key);
    return fs::path("app:/compiled/.terrain") / name;
}

void terrain_system::publish(std::shared_ptr<const terrain_data> data)
{
    if(!data)
    {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    known_[data->key] = data;
    unreadable_.erase(data->key);
    recent_.push_back(std::move(data));
    while(recent_.size() > RECENT_PUBLISHES)
    {
        recent_.pop_front();
    }
}

auto terrain_system::find(uint64_t key) -> std::shared_ptr<const terrain_data>
{
    if(key == 0)
    {
        return nullptr;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto found = known_.find(key);
        if(found != known_.end())
        {
            if(auto data = found->second.lock())
            {
                return data;
            }
            known_.erase(found);
        }
        if(unreadable_.count(key) != 0)
        {
            return nullptr;
        }
    }
    std::shared_ptr<const terrain_data> loaded = load_terrain_data(fs::resolve_protocol(get_bake_path(key)));
    if(loaded && loaded->key != key)
    {
        APPLOG_WARNING("The terrain file of bake {0:016x} holds another bake and was ignored.", key);
        loaded.reset();
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if(!loaded)
    {
        unreadable_.insert(key);
        return nullptr;
    }
    known_[key] = loaded;
    return loaded;
}

void terrain_system::on_frame_update(scene& scn, const frame_times& times)
{
    (void)times;
    // Also once the scene has no terrain left: the arrays and sun shadow maps of the last one go.
    release_idle_layer_arrays();
    release_idle_sun_shadows();
    auto& registry = *scn.registry;
    if(registry.storage<terrain_component>().empty())
    {
        return;
    }
    APP_SCOPE_PERF("Terrain/Update");
    auto& ctx = engine::context();
    registry.view<terrain_component>().each(
        [&](auto entity, auto&& terrain)
        {
            (void)entity;
            const uint64_t key = terrain.get_bake_key();
            const auto& data = terrain.get_data();
            const bool is_current = data ? data->key == key : key == 0;
            if(!is_current)
            {
                terrain.set_data(find(key));
            }
            if(&scn == &ctx.get_cached<ecs>().get_scene())
            {
                sync_colliders(ctx, terrain);
            }
        });
}

void terrain_system::sync_colliders(rtti::context& ctx, terrain_component& terrain)
{
    auto* physics = physics_system::find_running_backend(ctx);
    if(physics == nullptr)
    {
        return;
    }
    const auto owner = terrain.get_owner();
    const auto& data = terrain.get_data();
    const bool wants_colliders = terrain.collision && data && owner.all_of<active_component>();
    physical_terrain terrain_body;
    uint64_t wanted = 0;
    if(wants_colliders)
    {
        terrain_body.data = data;
        terrain_body.origin = terrain.get_origin();
        if(const auto material = terrain.get_physics_material().get())
        {
            terrain_body.material = *material;
        }
        terrain_body.layer_materials = make_layer_materials(terrain.get_layers(), terrain_body.material);
        const uint32_t layers = owner.all_of<layer_component>() ? owner.get<layer_component>().layers.mask : 0u;
        wanted = get_collider_signature(terrain_body, layers);
    }
    auto found = collider_signatures_.find(owner.entity());
    const uint64_t current = found != collider_signatures_.end() ? found->second : 0;
    if(wanted == current)
    {
        return;
    }
    if(wanted == 0)
    {
        physics->remove_terrain_colliders(owner);
        collider_signatures_.erase(owner.entity());
        return;
    }
    physics->set_terrain_colliders(owner, terrain_body);
    collider_signatures_[owner.entity()] = wanted;
}

void terrain_system::on_play_begin(rtti::context& ctx)
{
    collider_signatures_.clear();
    auto& scn = ctx.get_cached<ecs>().get_scene();
    auto& registry = *scn.registry;
    if(registry.storage<terrain_component>().empty())
    {
        return;
    }
    registry.view<terrain_component>().each(
        [&](auto /*entity*/, auto&& terrain)
        {
            const uint64_t key = terrain.get_bake_key();
            if(!terrain.get_data() || terrain.get_data()->key != key)
            {
                terrain.set_data(find(key));
            }
            sync_colliders(ctx, terrain);
        });
}

void terrain_system::on_play_end(rtti::context& ctx)
{
    (void)ctx;
    // The physics world goes with play, and every collider with it.
    collider_signatures_.clear();
}

void terrain_system::on_destroy_component(entt::registry& r, entt::entity e)
{
    auto& ctx = engine::context();
    // Colliders are made for the main scene's terrains alone.
    if(!ctx.has<terrain_system>() || !ctx.has<ecs>() || !ctx.get_cached<ecs>().is_main_registry(r))
    {
        return;
    }
    auto& system = ctx.get_cached<terrain_system>();
    auto found = system.collider_signatures_.find(e);
    if(found == system.collider_signatures_.end())
    {
        return;
    }
    system.collider_signatures_.erase(found);
    // Paused or running, the physics world holds the colliders until play ends.
    if(auto* physics = ctx.has<physics_system>() ? ctx.get_cached<physics_system>().get_backend() : nullptr)
    {
        physics->remove_terrain_colliders(entt::handle(r, e));
    }
}

} // namespace unravel
