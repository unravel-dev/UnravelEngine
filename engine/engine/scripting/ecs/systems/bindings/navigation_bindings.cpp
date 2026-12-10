#include "script_glue_common.h"
#include "script_bindings.h"

#include "../script_interop.h"

#include <engine/navigation/ecs/systems/nav_system.h>
#include <engine/navigation/nav_query.h>
#include <engine/navigation/nav_world.h>
#include <engine/settings/settings.h>

#include <algorithm>
#include <unordered_map>

namespace unravel
{
namespace
{

using managed_nav_hit = dotnetpp_backend::managed_interface::nav_hit;
using managed_nav_path_info = dotnetpp_backend::managed_interface::nav_path_info;
using managed_vector3 = dotnetpp_backend::managed_interface::vector3;

/// The world scripts query; null before the engine made it.
auto find_script_nav_world() -> nav_world*
{
    auto& ctx = engine::context();
    return ctx.has<nav_world>() ? &ctx.get_cached<nav_world>() : nullptr;
}

/// The filter of a script's NavFilter: its agent type, its excluded areas and its NAV_MAX_AREAS costs.
auto make_script_filter(int agent_type, uint32_t excluded_areas, const float* costs) -> nav_query_filter
{
    nav_query_filter filter;
    filter.agent_type = uint32_t(std::max(agent_type, 0));
    filter.excluded_areas = excluded_areas;
    if(costs != nullptr)
    {
        std::copy_n(costs, NAV_MAX_AREAS, filter.costs.begin());
    }
    return filter;
}

auto write_nav_hit(managed_nav_hit* out, const hpp::optional<nav_hit>& hit) -> bool
{
    if(!hit)
    {
        return false;
    }
    using converter = dotnet::managed_interface::converter;
    out->position = converter::convert<math::vec3, managed_vector3>(hit->position);
    out->normal = converter::convert<math::vec3, managed_vector3>(hit->normal);
    out->distance = hit->distance;
    out->area = int32_t(hit->area);
    out->island = hit->island;
    out->polygon = hit->polygon;
    return true;
}

/// The path a script read last, whose corners and reason it copies after the call that found it. Scripts run on the
/// main thread.
auto get_script_last_path() -> nav_path&
{
    static nav_path path;
    return path;
}

/// The path requests scripts wait for, by id.
struct script_path_requests
{
    std::unordered_map<uint32_t, std::shared_ptr<nav_path_request>> requests;
    uint32_t last_id = 0;
};

auto get_script_path_requests() -> script_path_requests&
{
    static script_path_requests requests;
    return requests;
}

/// Makes @p path the one the script reads next, and tells it what it holds.
void hand_path_to_script(nav_path path, managed_nav_path_info* info)
{
    auto& last = get_script_last_path();
    last = std::move(path);
    info->status = int32_t(last.status);
    info->corner_count = int32_t(last.corners.size());
    info->length = last.length;
    info->cost = last.cost;
    info->polygons_explored = int32_t(last.polygons_explored);
    info->has_reason = last.reason.empty() ? 0 : 1;
}

//-------------------------------------------------

auto internal_m2n_navigation_sample_position(managed_nav_hit* hit,
                                             const math::vec3& point,
                                             float max_distance,
                                             int agent_type,
                                             uint32_t excluded_areas,
                                             const float* costs) -> bool
{
    const auto* world = find_script_nav_world();
    return world != nullptr &&
           write_nav_hit(hit,
                         sample_nav_position(*world,
                                             point,
                                             max_distance,
                                             make_script_filter(agent_type, excluded_areas, costs)));
}

auto internal_m2n_navigation_find_path(managed_nav_path_info* info,
                                       const math::vec3& from,
                                       const math::vec3& to,
                                       int agent_type,
                                       uint32_t excluded_areas,
                                       const float* costs) -> bool
{
    nav_path path;
    if(const auto* world = find_script_nav_world())
    {
        find_nav_path(*world, from, to, make_script_filter(agent_type, excluded_areas, costs), path);
    }
    else
    {
        path.reason = "Navigation is not running.";
    }
    const bool is_complete = path.status == nav_path_status::complete;
    hand_path_to_script(std::move(path), info);
    return is_complete;
}

auto internal_m2n_navigation_copy_path_corners(managed_vector3* corners, int capacity) -> int
{
    using converter = dotnet::managed_interface::converter;
    const auto& path = get_script_last_path();
    const size_t count = std::min(path.corners.size(), size_t(std::max(capacity, 0)));
    for(size_t i = 0; i < count; ++i)
    {
        corners[i] = converter::convert<math::vec3, managed_vector3>(path.corners[i]);
    }
    return int(count);
}

auto internal_m2n_navigation_get_path_reason() -> std::string
{
    return get_script_last_path().reason;
}

auto internal_m2n_navigation_raycast(managed_nav_hit* hit,
                                     const math::vec3& from,
                                     const math::vec3& to,
                                     int agent_type,
                                     uint32_t excluded_areas,
                                     const float* costs) -> bool
{
    const auto* world = find_script_nav_world();
    return world != nullptr &&
           write_nav_hit(hit, raycast_nav(*world, from, to, make_script_filter(agent_type, excluded_areas, costs)));
}

auto internal_m2n_navigation_is_reachable(const math::vec3& from,
                                          const math::vec3& to,
                                          int agent_type,
                                          uint32_t excluded_areas,
                                          const float* costs) -> bool
{
    const auto* world = find_script_nav_world();
    return world != nullptr &&
           check_nav_reachable(*world, from, to, make_script_filter(agent_type, excluded_areas, costs)).is_reachable;
}

auto internal_m2n_navigation_random_point(managed_nav_hit* hit,
                                          const math::vec3& center,
                                          float radius,
                                          int agent_type,
                                          uint32_t excluded_areas,
                                          const float* costs) -> bool
{
    const auto* world = find_script_nav_world();
    return world != nullptr &&
           write_nav_hit(hit,
                         find_nav_random_point(*world,
                                               center,
                                               radius,
                                               make_script_filter(agent_type, excluded_areas, costs)));
}

auto internal_m2n_navigation_find_nearest_edge(managed_nav_hit* hit,
                                               const math::vec3& point,
                                               float max_distance,
                                               int agent_type,
                                               uint32_t excluded_areas,
                                               const float* costs) -> bool
{
    const auto* world = find_script_nav_world();
    return world != nullptr &&
           write_nav_hit(hit,
                         find_nav_nearest_edge(*world,
                                               point,
                                               max_distance,
                                               make_script_filter(agent_type, excluded_areas, costs)));
}

auto internal_m2n_navigation_find_agent_type(const std::string& name) -> int
{
    const auto* world = find_script_nav_world();
    if(world == nullptr)
    {
        return -1;
    }
    const auto& types = world->get_agent_types();
    const auto it = std::find_if(types.begin(),
                                 types.end(),
                                 [&](const nav_agent_type& type)
                                 {
                                     return type.name == name;
                                 });
    return it == types.end() ? -1 : int(it - types.begin());
}

auto internal_m2n_navigation_get_agent_type_name(int index) -> std::string
{
    const auto* world = find_script_nav_world();
    if(world == nullptr || index < 0 || size_t(index) >= world->get_agent_types().size())
    {
        return {};
    }
    return world->get_agent_types()[size_t(index)].name;
}

/// The project's areas: the settings' when there are any, else the built-in ones.
auto get_script_nav_areas() -> std::vector<nav_area_type>
{
    auto& ctx = engine::context();
    if(ctx.has<settings>() && !ctx.get<settings>().navigation.areas.empty())
    {
        return ctx.get<settings>().navigation.areas;
    }
    return get_builtin_nav_areas();
}

auto internal_m2n_navigation_find_area(const std::string& name) -> int
{
    const auto areas = get_script_nav_areas();
    const auto it = std::find_if(areas.begin(),
                                 areas.end(),
                                 [&](const nav_area_type& area)
                                 {
                                     return area.name == name;
                                 });
    return it == areas.end() ? -1 : int(it - areas.begin());
}

auto internal_m2n_navigation_get_area_name(int index) -> std::string
{
    const auto areas = get_script_nav_areas();
    return index >= 0 && size_t(index) < areas.size() ? areas[size_t(index)].name : std::string();
}

auto internal_m2n_navigation_request_path(const math::vec3& from,
                                          const math::vec3& to,
                                          int agent_type,
                                          uint32_t excluded_areas,
                                          const float* costs) -> uint32_t
{
    auto* world = find_script_nav_world();
    if(world == nullptr)
    {
        return 0;
    }
    auto& requests = get_script_path_requests();
    // Id 0 means no request.
    requests.last_id = requests.last_id == UINT32_MAX ? 1 : requests.last_id + 1;
    requests.requests[requests.last_id] =
        world->request_path(from, to, make_script_filter(agent_type, excluded_areas, costs));
    return requests.last_id;
}

auto internal_m2n_navigation_is_request_done(uint32_t request) -> bool
{
    const auto& requests = get_script_path_requests().requests;
    const auto it = requests.find(request);
    return it == requests.end() || it->second->is_done();
}

auto internal_m2n_navigation_take_request_path(uint32_t request, managed_nav_path_info* info) -> bool
{
    auto& requests = get_script_path_requests().requests;
    const auto it = requests.find(request);
    nav_path path;
    if(it == requests.end() || !it->second->is_done())
    {
        path.reason = "The path request was not answered: navigation is not running, or it was cancelled.";
    }
    else
    {
        path = it->second->get_path();
    }
    const bool is_complete = path.status == nav_path_status::complete;
    hand_path_to_script(std::move(path), info);
    return is_complete;
}

void internal_m2n_navigation_forget_request(uint32_t request)
{
    auto& requests = get_script_path_requests().requests;
    const auto it = requests.find(request);
    if(it != requests.end())
    {
        it->second->cancel();
        requests.erase(it);
    }
}

auto internal_m2n_navigation_request_build() -> uint32_t
{
    auto& ctx = engine::context();
    return ctx.has<nav_system>() ? ctx.get_cached<nav_system>().get_runtime().request_game_build() : 0;
}

auto internal_m2n_navigation_is_build_done(uint32_t build) -> bool
{
    auto& ctx = engine::context();
    return !ctx.has<nav_system>() || ctx.get_cached<nav_system>().get_runtime().is_game_build_done(build);
}

} // namespace

void forget_navigation_script_requests()
{
    auto& requests = get_script_path_requests().requests;
    for(auto& [id, request] : requests)
    {
        request->cancel();
    }
    requests.clear();
}

void register_navigation_script_bindings()
{
    APPLOG_TRACE("{}", __func__);
    auto reg = dotnet::internal_call_registry("Unravel.Core.Navigation");
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_navigation_sample_position);
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_navigation_find_path);
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_navigation_copy_path_corners);
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_navigation_get_path_reason);
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_navigation_raycast);
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_navigation_is_reachable);
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_navigation_random_point);
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_navigation_find_nearest_edge);
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_navigation_find_agent_type);
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_navigation_get_agent_type_name);
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_navigation_find_area);
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_navigation_get_area_name);
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_navigation_request_path);
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_navigation_is_request_done);
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_navigation_take_request_path);
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_navigation_forget_request);
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_navigation_request_build);
    UNRAVEL_ADD_INTERNAL_CALL(reg, internal_m2n_navigation_is_build_done);
}

} // namespace unravel
