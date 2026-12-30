#include "entity_inspect.h"

#include <engine/ecs/components/id_component.h>
#include <engine/ecs/components/tag_component.h>
#include <engine/ecs/components/transform_component.h>
#include <engine/meta/ecs/components/all_components.h>
#include <engine/meta/ecs/entity.hpp>
#include <engine/scripting/ecs/components/script_component.h>
#include <hpp/utility.hpp>
#include <math/math.h>
#include <serialization/associative_archive.h>
#include <serialization/serialization.h>
#include <string_utils/utils.h>
#include <uuid/generate_uuid.h>

#include <algorithm>
#include <charconv>
#include <logging/logging.h>
#include <sstream>

namespace unravel
{
namespace
{

using string_utils::make_json_string;

auto entity_name_tag(entt::handle entity, std::string& name, std::string& tag) -> void
{
    name.clear();
    tag.clear();
    if(auto* tag_comp = entity.try_get<tag_component>())
    {
        name = tag_comp->name;
        tag = tag_comp->tag;
    }
}

auto entity_parent_id(entt::handle entity) -> std::string
{
    if(auto* transform = entity.try_get<transform_component>())
    {
        if(auto parent = transform->get_parent())
        {
            return entity_id_string(parent);
        }
    }
    return {};
}

/// `,"skew":[...],"skew_local":[...]` when the world or local transform is skewed; empty otherwise, as most are.
auto skew_pose_fields(const transform_component& transform) -> std::string
{
    const auto& global = transform.get_transform_global();
    const auto& local = transform.get_transform_local();
    if(global.is_skew_zero() && local.is_skew_zero())
    {
        return {};
    }
    const auto& skew_world = global.get_skew();
    const auto& skew_local = local.get_skew();
    return fmt::format(R"(,"skew":[{:.6g},{:.6g},{:.6g}],"skew_local":[{:.6g},{:.6g},{:.6g}])",
                       skew_world.x,
                       skew_world.y,
                       skew_world.z,
                       skew_local.x,
                       skew_local.y,
                       skew_local.z);
}

} // namespace

auto find_entity_by_id(scene& scn, const std::string& id) -> entt::handle
{
    if(id.empty() || !scn.registry)
    {
        return {};
    }
    // Every scene entity has a transform; the scene's own reserved entity has nothing and is no one's to edit.
    // A uuid that matches nothing is a stale id: it names no entity, whatever its leading digits read as.
    if(auto uuid = hpp::uuid::from_string(id))
    {
        auto found = scn.find_entity_by_uuid(*uuid);
        return found && found.all_of<transform_component>() ? found : entt::handle{};
    }
    // Entities without an id component are addressed by their entt value, all digits.
    std::uint32_t value{};
    const auto* const end = id.data() + id.size();
    const auto [ptr, error] = std::from_chars(id.data(), end, value);
    const auto integral = static_cast<entt::entity>(value);
    if(error != std::errc{} || ptr != end || !scn.registry->valid(integral) ||
       !scn.registry->all_of<transform_component>(integral))
    {
        return {};
    }
    return entt::handle(*scn.registry, integral);
}

auto entity_id_string(entt::handle entity) -> std::string
{
    if(!entity)
    {
        return {};
    }
    if(auto* id = entity.try_get<id_component>())
    {
        return hpp::to_string(id->id);
    }
    return std::to_string(entt::to_integral(entity.entity()));
}

auto collect_component_pretty_names(entt::handle entity) -> std::vector<std::string>
{
    std::vector<std::string> names;
    if(!entity)
    {
        return names;
    }
    hpp::for_each_tuple_type<all_inspectable_components>(
        [&](auto index)
        {
            using ctype = std::tuple_element_t<decltype(index)::value, all_inspectable_components>;
            if(entity.all_of<ctype>())
            {
                auto type = entt::resolve<ctype>();
                names.emplace_back(entt::get_pretty_name(type));
            }
        });
    if(entity.all_of<script_component>())
    {
        auto type = entt::resolve<script_component>();
        names.emplace_back(entt::get_pretty_name(type));
    }
    return names;
}

auto entity_has_component_pretty_name(entt::handle entity, const std::string& component_pretty_name) -> bool
{
    if(!entity || component_pretty_name.empty())
    {
        return false;
    }
    const auto names = collect_component_pretty_names(entity);
    return std::find(names.begin(), names.end(), component_pretty_name) != names.end();
}

auto entity_has_script_type(entt::handle entity, const std::string& script_type_name) -> bool
{
    if(!entity || script_type_name.empty())
    {
        return false;
    }
    auto* sc = entity.try_get<script_component>();
    if(!sc)
    {
        return false;
    }
    for(const auto& obj : sc->get_script_components())
    {
        if(!obj.pinned)
        {
            continue;
        }
        const auto type = obj.pinned->get_object().get_type();
        if(type.get_fullname() == script_type_name || type.get_name() == script_type_name)
        {
            return true;
        }
    }
    return false;
}

auto entity_to_lean_json(entt::handle entity, bool include_parent_id) -> std::string
{
    if(!entity)
    {
        return "null";
    }
    std::string name;
    std::string tag;
    entity_name_tag(entity, name, tag);
    if(!include_parent_id)
    {
        return fmt::format(R"({{"id":{},"name":{}}})",
                           make_json_string(entity_id_string(entity)),
                           make_json_string(name));
    }
    const auto parent_id = entity_parent_id(entity);
    return fmt::format(R"({{"id":{},"name":{},"parent_id":{}}})",
                       make_json_string(entity_id_string(entity)),
                       make_json_string(name),
                       parent_id.empty() ? "null" : make_json_string(parent_id));
}

auto entity_to_pose_json(entt::handle entity) -> std::string
{
    if(!entity)
    {
        return "null";
    }
    std::string name;
    std::string tag;
    entity_name_tag(entity, name, tag);
    std::string parent_id;
    bool active = true;
    math::vec3 position_world{0.0f};
    math::vec3 rotation_world{0.0f};
    math::vec3 scale_world{1.0f};
    math::vec3 position_local{0.0f};
    math::vec3 rotation_local{0.0f};
    math::vec3 scale_local{1.0f};
    std::string skew_fields;
    if(auto* transform = entity.try_get<transform_component>())
    {
        active = transform->is_active();
        position_world = transform->get_position_global();
        rotation_world = transform->get_rotation_euler_global();
        scale_world = transform->get_scale_global();
        position_local = transform->get_position_local();
        rotation_local = transform->get_rotation_euler_local();
        scale_local = transform->get_scale_local();
        parent_id = entity_parent_id(entity);
        skew_fields = skew_pose_fields(*transform);
    }
    return fmt::format(
        R"({{"id":{},"name":{},"tag":{},"active":{},"parent_id":{},"position":[{:.6g},{:.6g},{:.6g}],"rotation_euler":[{:.6g},{:.6g},{:.6g}],"scale":[{:.6g},{:.6g},{:.6g}],"position_local":[{:.6g},{:.6g},{:.6g}],"rotation_euler_local":[{:.6g},{:.6g},{:.6g}],"scale_local":[{:.6g},{:.6g},{:.6g}]{}}})",
        make_json_string(entity_id_string(entity)),
        make_json_string(name),
        make_json_string(tag),
        active ? "true" : "false",
        parent_id.empty() ? "null" : make_json_string(parent_id),
        position_world.x,
        position_world.y,
        position_world.z,
        rotation_world.x,
        rotation_world.y,
        rotation_world.z,
        scale_world.x,
        scale_world.y,
        scale_world.z,
        position_local.x,
        position_local.y,
        position_local.z,
        rotation_local.x,
        rotation_local.y,
        rotation_local.z,
        scale_local.x,
        scale_local.y,
        scale_local.z,
        skew_fields);
}

auto entity_hierarchy_node_json(entt::handle entity,
                                int depth,
                                int max_depth,
                                size_t& nodes_emitted,
                                size_t node_limit,
                                bool& truncated) -> std::string
{
    if(!entity)
    {
        return "null";
    }
    if(nodes_emitted >= node_limit)
    {
        truncated = true;
        return "null";
    }
    ++nodes_emitted;
    std::string name;
    std::string tag;
    entity_name_tag(entity, name, tag);
    std::string children_json = "[]";
    if(depth < max_depth)
    {
        if(auto* transform = entity.try_get<transform_component>())
        {
            children_json = "[";
            bool first = true;
            for(auto child : transform->get_children())
            {
                if(nodes_emitted >= node_limit)
                {
                    truncated = true;
                    break;
                }
                auto child_json =
                    entity_hierarchy_node_json(child, depth + 1, max_depth, nodes_emitted, node_limit, truncated);
                if(child_json == "null")
                {
                    continue;
                }
                if(!first)
                {
                    children_json += ",";
                }
                first = false;
                children_json += child_json;
            }
            children_json += "]";
        }
    }
    return fmt::format(R"({{"id":{},"name":{},"children":{}}})",
                       make_json_string(entity_id_string(entity)),
                       make_json_string(name),
                       children_json);
}

auto entity_to_summary_json(entt::handle entity, int depth, int max_depth) -> std::string
{
    if(!entity)
    {
        return "null";
    }
    std::string name;
    std::string tag;
    entity_name_tag(entity, name, tag);
    std::string parent_id;
    bool active = true;
    math::vec3 position_world{0.0f};
    math::vec3 rotation_world{0.0f};
    math::vec3 scale_world{1.0f};
    math::vec3 position_local{0.0f};
    math::vec3 rotation_local{0.0f};
    math::vec3 scale_local{1.0f};
    if(auto* transform = entity.try_get<transform_component>())
    {
        active = transform->is_active();
        position_world = transform->get_position_global();
        rotation_world = transform->get_rotation_euler_global();
        scale_world = transform->get_scale_global();
        position_local = transform->get_position_local();
        rotation_local = transform->get_rotation_euler_local();
        scale_local = transform->get_scale_local();
        parent_id = entity_parent_id(entity);
    }
    auto components = collect_component_pretty_names(entity);
    std::string components_json = "[";
    for(size_t i = 0; i < components.size(); ++i)
    {
        if(i > 0)
        {
            components_json += ",";
        }
        components_json += make_json_string(components[i]);
    }
    components_json += "]";
    const auto* transform = entity.try_get<transform_component>();
    const size_t child_count = transform != nullptr ? transform->get_children().size() : 0;
    // Past max_depth the children are only counted: an empty list would read as "no children".
    std::string children_json;
    if(depth < max_depth && transform != nullptr)
    {
        children_json = R"(,"children":[)";
        const auto& children = transform->get_children();
        for(size_t i = 0; i < children.size(); ++i)
        {
            if(i > 0)
            {
                children_json += ",";
            }
            children_json += entity_to_summary_json(children[i], depth + 1, max_depth);
        }
        children_json += "]";
    }
    return fmt::format(
        R"({{"id":{},"name":{},"tag":{},"active":{},"parent_id":{},"position":[{:.6g},{:.6g},{:.6g}],"rotation_euler":[{:.6g},{:.6g},{:.6g}],"scale":[{:.6g},{:.6g},{:.6g}],"position_local":[{:.6g},{:.6g},{:.6g}],"rotation_euler_local":[{:.6g},{:.6g},{:.6g}],"scale_local":[{:.6g},{:.6g},{:.6g}],"components":{},"child_count":{}{}}})",
        make_json_string(entity_id_string(entity)),
        make_json_string(name),
        make_json_string(tag),
        active ? "true" : "false",
        parent_id.empty() ? "null" : make_json_string(parent_id),
        position_world.x,
        position_world.y,
        position_world.z,
        rotation_world.x,
        rotation_world.y,
        rotation_world.z,
        scale_world.x,
        scale_world.y,
        scale_world.z,
        position_local.x,
        position_local.y,
        position_local.z,
        rotation_local.x,
        rotation_local.y,
        rotation_local.z,
        scale_local.x,
        scale_local.y,
        scale_local.z,
        components_json,
        child_count,
        children_json);
}

auto entity_components_serialized(entt::handle entity) -> std::string
{
    if(!entity)
    {
        return {};
    }
    // Full entity persistence path — pushes save_context (required for Transform links).
    std::stringstream stream;
    save_to_stream(stream, entt::const_handle{entity});
    return stream.str();
}

} // namespace unravel
