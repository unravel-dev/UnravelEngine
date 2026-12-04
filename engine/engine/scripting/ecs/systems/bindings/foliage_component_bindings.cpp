#include "script_glue_common.h"
#include "script_bindings.h"

#include "../script_interop.h"

#include <engine/engine.h>
#include <engine/foliage/ecs/components/foliage_component.h>
#include <engine/foliage/ecs/systems/foliage_system.h>
#include <engine/foliage/foliage_query.h>

#include <algorithm>
#include <string>

namespace unravel
{
namespace
{

/// A plant as C# reads it (Unravel.Core.FoliageInstance): the same fields in the same order, in the managed vector
/// types, since the engine's own are aligned wider than C#'s.
struct script_foliage_instance
{
    uint32_t id{};
    int32_t type{};
    dotnetpp_backend::managed_interface::vector3 position{};
    dotnetpp_backend::managed_interface::quaternion rotation{};
    dotnetpp_backend::managed_interface::vector3 up{};
    float yaw{};
    float scale{1.0f};
};
static_assert(sizeof(script_foliage_instance) == 56 && alignof(script_foliage_instance) == 4,
              "FoliageInstance in C# reads 56 bytes a plant.");

/// A world plant as C# reads it.
auto to_script_instance(const foliage_world_instance& plant) -> script_foliage_instance
{
    using converter = dotnet::managed_interface::converter;
    script_foliage_instance item;
    item.id = plant.id;
    item.type = int32_t(plant.type);
    item.position = converter::convert<math::vec3, dotnetpp_backend::managed_interface::vector3>(plant.position);
    item.rotation = converter::convert<math::quat, dotnetpp_backend::managed_interface::quaternion>(plant.rotation);
    item.up = converter::convert<math::vec3, dotnetpp_backend::managed_interface::vector3>(plant.up);
    item.yaw = plant.yaw;
    item.scale = plant.scale;
    return item;
}

/**
 * @brief The plants of the Foliage component on @p id within @p radius metres of world @p center in @p shape
 * (Unravel.Core.FoliageQueryShape), of palette type @p type (below 0: every type), the @p limit nearest. Hidden plants
 * and the ones the component's and the project's density thin are left out, as the draw leaves them out.
 */
auto internal_m2n_foliage_find_instances(entt::entity id, const math::vec3& center, float radius, int32_t limit, int32_t type, int32_t shape)
    -> std::vector<script_foliage_instance>
{
    std::vector<script_foliage_instance> found;
    auto comp = safe_get_component<foliage_component>(id);
    if(!comp || limit <= 0 || !(radius >= 0.0f))
    {
        return found;
    }
    const auto& foliage = engine::context().get_cached<foliage_system>();
    const auto store = foliage.find_store(comp->get_store());
    if(!store)
    {
        return found;
    }
    foliage_query_params params;
    params.centre = center;
    params.radius = radius;
    params.limit = size_t(limit);
    params.type = type;
    params.shape = shape == int32_t(foliage_query_shape::column) ? foliage_query_shape::column : foliage_query_shape::sphere;
    params.density = foliage.get_drawn_density(*comp);
    params.hidden = &comp->get_hidden_instances();
    for(const auto& plant : query_foliage(*store, get_foliage_component_world(*comp), params))
    {
        found.push_back(to_script_instance(plant));
    }
    return found;
}

/// Whether the placed plants of the Foliage component on @p id can be read: true at once without a store.
auto internal_m2n_foliage_is_loaded(entt::entity id) -> bool
{
    auto comp = safe_get_component<foliage_component>(id);
    if(!comp)
    {
        return false;
    }
    return !comp->get_store() || engine::context().get_cached<foliage_system>().find_store(comp->get_store()) != nullptr;
}

/// The name of palette type @p index of the Foliage component on @p id: its asset's file name; empty past the palette.
auto internal_m2n_foliage_get_type_name(entt::entity id, int32_t index) -> std::string
{
    auto comp = safe_get_component<foliage_component>(id);
    if(!comp || index < 0 || size_t(index) >= comp->get_types().size())
    {
        return {};
    }
    return comp->get_types()[size_t(index)].name();
}

void internal_m2n_foliage_hide_instance(entt::entity id, uint32_t instance)
{
    if(auto comp = safe_get_component<foliage_component>(id))
    {
        comp->hide_instance(instance);
    }
}

void internal_m2n_foliage_show_instance(entt::entity id, uint32_t instance)
{
    if(auto comp = safe_get_component<foliage_component>(id))
    {
        comp->show_instance(instance);
    }
}

auto internal_m2n_foliage_is_hidden(entt::entity id, uint32_t instance) -> bool
{
    if(auto comp = safe_get_component<foliage_component>(id))
    {
        return comp->get_hidden_instances().count(instance) != 0;
    }
    return false;
}

auto internal_m2n_foliage_get_instance_count(entt::entity id) -> int32_t
{
    if(auto comp = safe_get_component<foliage_component>(id))
    {
        const size_t count = engine::context().get_cached<foliage_system>().get_kept_instance_count(comp->get_store());
        return int32_t(std::min<size_t>(count, size_t(INT32_MAX)));
    }
    return 0;
}

auto internal_m2n_foliage_get_type_count(entt::entity id) -> int32_t
{
    if(auto comp = safe_get_component<foliage_component>(id))
    {
        return int32_t(comp->get_types().size());
    }
    return 0;
}

auto internal_m2n_foliage_get_density_scale(entt::entity id) -> float
{
    if(auto comp = safe_get_component<foliage_component>(id))
    {
        return comp->get_density_scale();
    }
    return 0.0f;
}

void internal_m2n_foliage_set_density_scale(entt::entity id, float value)
{
    if(auto comp = safe_get_component<foliage_component>(id))
    {
        comp->set_density_scale(value);
    }
}

auto internal_m2n_foliage_get_distance_scale(entt::entity id) -> float
{
    if(auto comp = safe_get_component<foliage_component>(id))
    {
        return comp->get_distance_scale();
    }
    return 0.0f;
}

void internal_m2n_foliage_set_distance_scale(entt::entity id, float value)
{
    if(auto comp = safe_get_component<foliage_component>(id))
    {
        comp->set_distance_scale(value);
    }
}

auto internal_m2n_foliage_get_casts_shadows(entt::entity id) -> bool
{
    if(auto comp = safe_get_component<foliage_component>(id))
    {
        return comp->casts_shadows;
    }
    return false;
}

void internal_m2n_foliage_set_casts_shadows(entt::entity id, bool value)
{
    if(auto comp = safe_get_component<foliage_component>(id))
    {
        comp->casts_shadows = value;
    }
}

auto internal_m2n_foliage_get_bodies_bend_plants(entt::entity id) -> bool
{
    if(auto comp = safe_get_component<foliage_component>(id))
    {
        return comp->bodies_bend_plants;
    }
    return false;
}

void internal_m2n_foliage_set_bodies_bend_plants(entt::entity id, bool value)
{
    if(auto comp = safe_get_component<foliage_component>(id))
    {
        comp->bodies_bend_plants = value;
    }
}

auto internal_m2n_foliage_get_plants_collide(entt::entity id) -> bool
{
    if(auto comp = safe_get_component<foliage_component>(id))
    {
        return comp->plants_collide;
    }
    return false;
}

void internal_m2n_foliage_set_plants_collide(entt::entity id, bool value)
{
    if(auto comp = safe_get_component<foliage_component>(id))
    {
        comp->plants_collide = value;
    }
}

} // namespace

void register_foliage_component_script_bindings()
{
    auto reg = dotnet::internal_call_registry("Unravel.Core.FoliageComponent");
    reg.add_internal_call("internal_m2n_foliage_find_instances", script_internal_call(internal_m2n_foliage_find_instances));
    reg.add_internal_call("internal_m2n_foliage_is_loaded", script_internal_call(internal_m2n_foliage_is_loaded));
    reg.add_internal_call("internal_m2n_foliage_get_type_name", script_internal_call(internal_m2n_foliage_get_type_name));
    reg.add_internal_call("internal_m2n_foliage_hide_instance", script_internal_call(internal_m2n_foliage_hide_instance));
    reg.add_internal_call("internal_m2n_foliage_show_instance", script_internal_call(internal_m2n_foliage_show_instance));
    reg.add_internal_call("internal_m2n_foliage_is_hidden", script_internal_call(internal_m2n_foliage_is_hidden));
    reg.add_internal_call("internal_m2n_foliage_get_instance_count", script_internal_call(internal_m2n_foliage_get_instance_count));
    reg.add_internal_call("internal_m2n_foliage_get_type_count", script_internal_call(internal_m2n_foliage_get_type_count));
    reg.add_internal_call("internal_m2n_foliage_get_density_scale", script_internal_call(internal_m2n_foliage_get_density_scale));
    reg.add_internal_call("internal_m2n_foliage_set_density_scale", script_internal_call(internal_m2n_foliage_set_density_scale));
    reg.add_internal_call("internal_m2n_foliage_get_distance_scale", script_internal_call(internal_m2n_foliage_get_distance_scale));
    reg.add_internal_call("internal_m2n_foliage_set_distance_scale", script_internal_call(internal_m2n_foliage_set_distance_scale));
    reg.add_internal_call("internal_m2n_foliage_get_casts_shadows", script_internal_call(internal_m2n_foliage_get_casts_shadows));
    reg.add_internal_call("internal_m2n_foliage_set_casts_shadows", script_internal_call(internal_m2n_foliage_set_casts_shadows));
    reg.add_internal_call("internal_m2n_foliage_get_bodies_bend_plants", script_internal_call(internal_m2n_foliage_get_bodies_bend_plants));
    reg.add_internal_call("internal_m2n_foliage_set_bodies_bend_plants", script_internal_call(internal_m2n_foliage_set_bodies_bend_plants));
    reg.add_internal_call("internal_m2n_foliage_get_plants_collide", script_internal_call(internal_m2n_foliage_get_plants_collide));
    reg.add_internal_call("internal_m2n_foliage_set_plants_collide", script_internal_call(internal_m2n_foliage_set_plants_collide));
}

} // namespace unravel
