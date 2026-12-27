#include "inspectors.h"
#include "editor/editing/editing_manager.h"
#include <editor/editing/authoring_root.h>
#include "editor/hub/panels/entity_panel.h"
#include "editor/imgui/integration/fonts/icons/icons_material_design_icons.h"
#include "editor/imgui/integration/imgui.h"
#include "entt/core/any.hpp"
#include "imgui_widgets/utils.h"
#include "inspector.h"
#include "inspector_container_widgets.h"
#include "property_path_generator.h"


#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"
#include "reflection/reflection.h"
#include "string_utils/utils.h"
#include <engine/ecs/components/id_component.h>
#include <engine/ecs/components/prefab_component.h>
#include <engine/ecs/components/tag_component.h>
#include <engine/ecs/components/transform_component.h>
#include <engine/engine.h>
#include <engine/meta/ecs/entity.hpp>
#include <engine/rendering/ecs/components/model_component.h>
#include <engine/rendering/ecs/components/text_component.h>
#include <engine/rendering/ecs/components/light_component.h>
#include <engine/meta/ecs/components/script_component.hpp>
#include <engine/scripting/ecs/components/script_component.h>
#include <engine/ui/ecs/components/ui_document_component.h>
#include <algorithm>
#include <cctype>
#include <functional>
#include <hpp/optional.hpp>
#include <iterator>
#include <ser20/external/simdjson/simdjson.h>
#include <editor/system/mcp/mcp_meta_properties.h>
#include "multi_edit.h"
#include <serialization/serialization.h>
#include <sstream>
#include <unordered_map>
#include <vector>

namespace ImGui
{
    auto GetStyleColor(ImGuiCol idx, float multiplier = 1.0f) -> ImVec4
    {
        auto color = ImGui::GetStyleColorVec4(idx);
        color.x *= multiplier;
        color.y *= multiplier;
        color.z *= multiplier;
        return color;
    }
}

namespace unravel
{
namespace
{
int debug_view{0};

}
inspector_registry::inspector_registry()
{
    auto base_inspector_type = entt::resolve<inspector>();
    auto inspector_types = entt::get_derived_types(base_inspector_type);
    for(auto& inspector_type : inspector_types)
    {
        auto inspected_type_var = entt::get_attribute(inspector_type, "inspected_type");
        if(inspected_type_var)
        {
            // auto inspected_type = inspected_type_var.cast<entt::meta_type>();
            inspector_type.invoke("create_and_register"_hs, {}, inspected_type_var, entt::forward_as_meta(type_map));
        }
    }
}

void push_debug_view()
{
    debug_view++;
}
void pop_debug_view()
{
    debug_view--;
}
auto is_debug_view() -> bool
{
    return debug_view > 0;
}

void focus_row_on_undo_redo(rtti::context& ctx, const std::string& step_name)
{
    const auto& undo_stack = ctx.get_cached<editing_manager>().undo_stack;
    if(step_name.empty() || undo_stack.last_action_name != step_name)
    {
        return;
    }
    if(undo_stack.last_action_elapsed_time < delta_t(1.0f))
    {
        ImGui::DrawItemActivityOutline(ImGui::OutlineFlags_WhenCalled | ImGui::OutlineFlags_HighlightActive);
    }
    if(undo_stack.last_action_elapsed_time < delta_t(0.1f))
    {
        ImGui::SetScrollHereY();
    }
}

namespace
{
/// Defined further down, next to the other prefab-root helpers.
auto is_another_documents_content(entt::handle entity, const asset_handle<prefab>& source) -> bool;
/// Defined further down, next to the change collection.
auto diff_overrides(entt::handle root, const std::set<prefab_property_override_data>& before) -> prefab_override_record;

/// Open inspect_without_undo_scope instances; inspectors draw on the main thread only.
int no_undo_depth = 0;
} // namespace

inspect_without_undo_scope::inspect_without_undo_scope()
{
    ++no_undo_depth;
}

inspect_without_undo_scope::~inspect_without_undo_scope()
{
    --no_undo_depth;
}

auto inspect_without_undo_scope::is_active() -> bool
{
    return no_undo_depth > 0;
}

auto add_property_action(rtti::context& ctx,
                         prefab_override_context& override_ctx,
                         inspect_result& result,
                         meta_any_proxy& var_proxy,
                         const entt::meta_any& old_var,
                         const entt::meta_any& new_var,
                         const entt::meta_custom& custom) -> bool
{
    if(inspect_without_undo_scope::is_active())
    {
        // Written at once, as the action would; the owner of the value records the step. Once a nested
        // property has written itself, the enclosing value here is the copy taken before that write and is
        // left alone, as the action path leaves it.
        if(!result.change_recorded)
        {
            var_proxy.impl->setter(var_proxy, new_var, 0);
            result.change_recorded = true;
        }
        return true;
    }
    if(!result.change_recorded && multi_edit::covers_edit())
    {
        // Every selected entity takes the edit, in one step that records each one's overrides itself.
        multi_edit::record_edit(ctx,
                                var_proxy.impl->name,
                                override_ctx.get_row_path(),
                                override_ctx.get_pretty_row_path(),
                                [&]()
                                {
                                    var_proxy.impl->setter(var_proxy, new_var, 0);
                                });
        result.change_recorded = true;
        return true;
    }
    if(result.change_recorded)
    {
        // A row inside this value took the edit and recorded its override at its own path; an
        // override recorded here would cover the whole value and replace that one.
        return true;
    }

    std::function<void()> on_success = nullptr;
    std::function<void()> on_undo = nullptr;

    // The override list as it is before this edit records anything (record_override records at
    // once), so undo can put it back as it was: the new override goes, and the narrower ones it
    // replaced come back. An edit of a row overridden already changes nothing in the list.
    std::set<prefab_property_override_data> overrides_before;
    if(override_ctx.is_active && override_ctx.prefab_root_entity)
    {
        if(const auto* root_prefab = override_ctx.prefab_root_entity.try_get<prefab_component>())
        {
            overrides_before = root_prefab->local.overrides;
        }
    }

    if(override_ctx.record_override())
    {
        auto component_type_name = override_ctx.path_context.get_component_type_name();
        auto component_type_pretty_name = override_ctx.pretty_path_context.get_component_type_name();
        auto prop_path = override_ctx.path_context.get_current_path();
        auto prop_pretty_path = override_ctx.pretty_path_context.get_current_path();
        // What the edit changed in the list: what record_override changed, and once the action
        // has run the first time, what it marked besides (the local path of a global transform
        // edit). The setter may report no change on that run (a field that wrote the live value
        // as it was drawn), so the first part is read here. A redo changes the list the same way.
        struct override_changes
        {
            prefab_override_record record;
            bool includes_first_run{};
        };
        auto changes = std::make_shared<override_changes>();
        changes->record = diff_overrides(override_ctx.prefab_root_entity, overrides_before);
        on_success = [entity = override_ctx.entity,
                      component_type_name,
                      component_type_pretty_name,
                      prop_path,
                      prop_pretty_path,
                      overrides_before = std::move(overrides_before),
                      changes]()
        {
            prefab_override_context::mark_property_as_changed(entity, component_type_name, component_type_pretty_name, prop_path, prop_pretty_path);
            if(!changes->includes_first_run)
            {
                changes->record = diff_overrides(prefab_override_context::find_prefab_root_entity(entity), overrides_before);
                changes->includes_first_run = true;
            }
        };
        on_undo = [changes]()
        {
            prefab_override_context::restore_overrides(changes->record);
        };
    }
    auto& em = ctx.get_cached<editing_manager>();
    em.do_action<property_action_t>({}, var_proxy, old_var, new_var, custom, on_success, on_undo);
    result.change_recorded = true;
    return true;
}

auto prefab_override_context::begin_prefab_inspection(entt::handle e) -> bool
{
    end_prefab_inspection();

    auto prefab_root = find_prefab_root_entity(e);

    if(prefab_root)
    {
        auto prefab_comp = prefab_root.try_get<prefab_component>();
        if(prefab_comp)
        {
            // Initialize override tracking for this prefab instance
            prefab_root_entity = prefab_root;
            entity = e;
            is_active = true;

            // Overridden here or by a document above - both read as "not the prefab's value".
            is_path_overridden_callback =
                [about = collect_statements_about(prefab_root), entity_copy = e](const hpp::uuid& entity_uuid,
                                                                                const std::string& component_path)
            {
                return about.local.has_override({}, entity_uuid, component_path) ||
                       about.stated.has_override({}, entity_uuid, component_path);
            };

            // Get and set the entity UUID for both path contexts
            auto entity_uuid = get_entity_prefab_uuid(e);

            set_entity_uuid(entity_uuid);

            return true;
        }
    }

    return false;
}

void prefab_override_context::end_prefab_inspection()
{
    is_active = false;
    prefab_root_entity = {};
    entity = {};
    path_context = {};
    pretty_path_context = {};
}

auto prefab_override_context::record_override() -> bool
{
    if(!is_active || !prefab_root_entity)
    {
        return false;
    }

    auto* prefab_comp = prefab_root_entity.try_get<prefab_component>();
    if(prefab_comp)
    {
        // Get the entity UUID and component paths
        auto entity_uuid = path_context.get_entity_uuid();
        if(is_another_documents_content(entity, prefab_comp->source) ||
           exists_in_prefab(prefab_scene,
                            prefab_comp->source,
                            entity_uuid,
                            path_context.get_component_type_name(),
                            path_context.get_current_path()))
        {
            // Build technical component path: "component_type/property_path"
            std::string component_path = path_context.get_current_path_with_component_type();
            // Build pretty component path: "PrettyComponentType/PrettyPropertyPath"
            std::string pretty_component_path = pretty_path_context.get_current_path_with_component_type();
            // Add the new override with both technical and pretty paths
            prefab_comp->add_override(entity_uuid, component_path, pretty_component_path);
            prefab_comp->changed = true;
            return true;
        }
    }
    return true;
}

auto prefab_override_context::reset_override() -> bool
{
    if(!is_active || !prefab_root_entity)
    {
        return false;
    }
    
    auto* prefab_comp = prefab_root_entity.try_get<prefab_component>();
    if(prefab_comp)
    {
        prefab_comp->remove_override(path_context.get_entity_uuid(), path_context.get_current_path_with_component_type());
        prefab_comp->changed = true;
        
        auto& ctx = engine::context();
        auto& em = ctx.get_cached<editing_manager>();
        // From the top: the reverted value may be owned by a containing document - a nested
        // root's placement is - and only that document's replay can restore it.
        em.sync_after_override_change(ctx, prefab_root_entity);
        return true;
    }
    return false;
}

void prefab_override_context::set_entity_uuid(const hpp::uuid& uuid)
{
    if(!is_active)
    {
        return;
    }
    path_context.set_entity_uuid(uuid);
    pretty_path_context.set_entity_uuid(uuid);
}

void prefab_override_context::set_component_type(const std::string& type, const std::string& pretty_type)
{
    // Rows are named from their component down.
    row_segments.clear();
    pretty_row_segments.clear();
    if(!is_active)
    {
        return;
    }

    path_context.set_component_type(type);
    pretty_path_context.set_component_type(pretty_type);
}

namespace
{
/// The segments as a document path: "materials[0]/roughness", an element's index joined to its array without a
/// separator, as the override paths and the serializer's paths name it.
auto join_row_segments(const std::vector<std::string>& segments) -> std::string
{
    std::string path;
    for(const auto& segment : segments)
    {
        const bool is_element = !segment.empty() && segment.front() == '[';
        path += (path.empty() || is_element ? "" : "/") + segment;
    }
    return path;
}
} // namespace

auto prefab_override_context::get_row_path() const -> std::string
{
    return join_row_segments(row_segments);
}

auto prefab_override_context::get_pretty_row_path() const -> std::string
{
    return join_row_segments(pretty_row_segments);
}

void prefab_override_context::push_segment(const std::string& segment, const std::string& pretty_segment)
{
    row_segments.push_back(segment);
    pretty_row_segments.push_back(pretty_segment);
    if(!is_active)
    {
        return;
    }

    path_context.push_segment(segment);
    pretty_path_context.push_segment(pretty_segment);

    if(is_path_overridden())
    {
        ImGui::PushFont(ImGui::Font::ExtraBold);
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_CheckMark, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
    }
}

void prefab_override_context::pop_segment()
{
    if(!row_segments.empty())
    {
        row_segments.pop_back();
        pretty_row_segments.pop_back();
    }
    if(!is_active)
    {
        return;
    }

    if(is_path_overridden())
    {
        ImGui::PopStyleColor(2);
        ImGui::PopFont();
    }

    path_context.pop_segment();
    pretty_path_context.pop_segment();
}

prefab_override_path_cut_scope::prefab_override_path_cut_scope(prefab_override_context& override_ctx, size_t depth)
    : override_ctx_(override_ctx)
    , is_cut_(override_ctx.row_segments.size() > depth)
{
    if(!is_cut_)
    {
        return;
    }
    path_ = override_ctx_.path_context;
    pretty_path_ = override_ctx_.pretty_path_context;
    rows_ = override_ctx_.row_segments;
    pretty_rows_ = override_ctx_.pretty_row_segments;
    // The segments go without pop_segment: the rows they name are still drawn, in the style they began with.
    while(override_ctx_.row_segments.size() > depth)
    {
        override_ctx_.row_segments.pop_back();
        override_ctx_.pretty_row_segments.pop_back();
        if(override_ctx_.is_active)
        {
            override_ctx_.path_context.pop_segment();
            override_ctx_.pretty_path_context.pop_segment();
        }
    }
}

prefab_override_path_cut_scope::~prefab_override_path_cut_scope()
{
    if(!is_cut_)
    {
        return;
    }
    override_ctx_.path_context = path_;
    override_ctx_.pretty_path_context = pretty_path_;
    override_ctx_.row_segments = rows_;
    override_ctx_.pretty_row_segments = pretty_rows_;
}

/// How many segments of the drawn row's path name the object the row is a property of.
static auto get_row_object_depth(const prefab_override_context& override_ctx) -> size_t
{
    return override_ctx.row_segments.size() - std::min<size_t>(override_ctx.row_segments.size(), 1);
}

sibling_row_path_scope::sibling_row_path_scope(prefab_override_context& override_ctx, const entt::meta_data& sibling)
    : cut_(override_ctx, get_row_object_depth(override_ctx))
    , override_ctx_(override_ctx)
{
    override_ctx_.push_segment(entt::get_name(sibling), entt::get_pretty_name(sibling));
}

sibling_row_path_scope::~sibling_row_path_scope()
{
    override_ctx_.pop_segment();
}

/**
 * @brief Finds the prefab root entity by traversing up the parent hierarchy
 * @param entity The entity to start searching from
 * @return A handle to the entity with prefab_component, or empty handle if not found
 */
auto prefab_override_context::find_prefab_root_entity(entt::handle entity) -> entt::handle
{
    if(!entity)
    {
        return {};
    }

    auto current_entity = entity;

    // Traverse up the parent hierarchy looking for a prefab_component
    while(current_entity)
    {
        if(current_entity.try_get<prefab_component>())
        {
            // The prefab being edited is an instance of its own file, but editing its content
            // is not deviating from that file - it is writing it. Nothing under it records as
            // an override of it; instances nested inside it are still found, since the walk
            // reaches them first.
            if(is_authoring_root(current_entity))
            {
                return {};
            }
            return current_entity;
        }

        // Move to parent entity
        auto* transform = current_entity.try_get<transform_component>();
        if(!transform)
        {
            break;
        }

        current_entity = transform->get_parent();
    }

    return {}; // No prefab component found in hierarchy
}
/**
 * @brief Get the UUID of an entity from its id_component
 * @param entity The entity to get the UUID from
 * @return The UUID as a string, or empty string if entity has no id_component
 */
auto prefab_override_context::get_entity_prefab_uuid(entt::handle entity) -> hpp::uuid
{
    if(!entity)
    {
        return hpp::uuid{};
    }

    auto* id_comp = entity.try_get<prefab_id_component>();
    if(!id_comp)
    {
        return hpp::uuid{};
    }

    return id_comp->id;
}
namespace
{
/// Content a document other than the instance's own asset introduced here - an entity the
/// containing prefab added inside this instance. The asset's file cannot vouch for it
/// (exists_in_prefab), but a document does restate it, so an edit here is an override.
auto is_another_documents_content(entt::handle entity, const asset_handle<prefab>& source) -> bool
{
    const auto* id_comp = entity.try_get<prefab_id_component>();
    return id_comp != nullptr && !id_comp->document.is_nil() && id_comp->document != source.uid();
}

/// An instance root with no instance above it. Its placement belongs to the scene: no prefab
/// restates it, so a position or rotation "override" on it has nothing to revert to and would
/// only ever be noise in the changes list.
auto is_top_level_instance_root(entt::handle entity) -> bool
{
    if(!entity || !entity.all_of<prefab_component>())
    {
        return false;
    }
    const auto* trans_comp = entity.try_get<transform_component>();
    auto current = trans_comp != nullptr ? trans_comp->get_parent() : entt::handle{};
    while(current)
    {
        if(current.all_of<prefab_component>())
        {
            // An instance directly under the prefab being edited counts as top-level for this
            // purpose: that root is upstream of its own file, so no document states this
            // instance's placement, and a position or rotation override here would have
            // nothing to revert to. The placement is simply the prefab's content.
            return is_authoring_root(current);
        }
        const auto* parent_trans = current.try_get<transform_component>();
        current = parent_trans != nullptr ? parent_trans->get_parent() : entt::handle{};
    }
    return true;
}
} // namespace

void prefab_override_context::mark_transform_as_changed(entt::handle entity,
                                                        bool position,
                                                        bool rotation,
                                                        bool scale,
                                                        bool skew)
{
    if(is_top_level_instance_root(entity))
    {
        position = false;
        rotation = false;
    }

    if(position)
    {
        mark_property_as_changed(entity, entt::resolve<transform_component>(), "local_transform/position");
    }
    if(rotation)
    {
        mark_property_as_changed(entity, entt::resolve<transform_component>(), "local_transform/rotation");
    }
    if(scale)
    {
        mark_property_as_changed(entity, entt::resolve<transform_component>(), "local_transform/scale");
    }
    if(skew)
    {
        mark_property_as_changed(entity, entt::resolve<transform_component>(), "local_transform/skew");
    }
}


void prefab_override_context::mark_transform_global_as_changed(entt::handle entity,
                                                        bool position,
                                                        bool rotation,
                                                        bool scale,
                                                        bool skew)
{
    // also changes local transform
    mark_transform_as_changed(entity, position, rotation, scale, skew);

    if(is_top_level_instance_root(entity))
    {
        position = false;
        rotation = false;
    }

    if(position)
    {
        mark_property_as_changed(entity, entt::resolve<transform_component>(), "global_transform/position");
    }
    if(rotation)
    {
        mark_property_as_changed(entity, entt::resolve<transform_component>(), "global_transform/rotation");
    }
    if(scale)
    {
        mark_property_as_changed(entity, entt::resolve<transform_component>(), "global_transform/scale");
    }
    if(skew)
    {
        mark_property_as_changed(entity, entt::resolve<transform_component>(), "global_transform/skew");
    }
}

void prefab_override_context::mark_active_as_changed(entt::handle entity)
{
    mark_property_as_changed(entity, entt::resolve<transform_component>(), "active");
}

void prefab_override_context::mark_text_area_as_changed(entt::handle entity)
{
    mark_property_as_changed(entity, entt::resolve<text_component>(), "area");
}

void prefab_override_context::mark_ui_document_size_as_changed(entt::handle entity)
{
    mark_property_as_changed(entity, entt::resolve<ui_document_component>(), "size");
}

void prefab_override_context::mark_materials_as_changed(entt::handle entity,
                                                        const std::vector<asset_handle<material>>& before)
{
    const auto* model_comp = entity ? entity.try_get<model_component>() : nullptr;
    if(model_comp == nullptr)
    {
        return;
    }
    const auto& after = model_comp->get_model().get_shared_materials();
    if(after.size() != before.size())
    {
        mark_property_as_changed(entity, entt::resolve<model_component>(), "model/materials");
        return;
    }
    for(size_t slot = 0; slot < after.size(); ++slot)
    {
        if(after[slot] == before[slot])
        {
            continue;
        }
        const auto element = "[" + std::to_string(slot) + "]";
        mark_property_as_changed(entity,
                                 entt::resolve<model_component>(),
                                 "model/materials" + element,
                                 "Model/Materials" + element);
    }
}

void prefab_override_context::mark_material_instance_as_changed(entt::handle entity, uint32_t slot)
{
    // The path the inspector records for the slot, so an edit made either way states the same override.
    const auto element = "[" + std::to_string(slot) + "]";
    mark_property_as_changed(entity,
                             entt::resolve<model_component>(),
                             "model/material_instances" + element,
                             "Model/Material Instances" + element);
}

void prefab_override_context::mark_morph_weight_as_changed(entt::handle entity, const std::string& name)
{
    // The path the Model component's LOAD merges weights by.
    mark_property_as_changed(entity, entt::resolve<model_component>(), "morph_weights/" + name, "Morph Targets/" + name);
}

void prefab_override_context::mark_property_as_changed(entt::handle entity,
                                                       const entt::meta_type& component_type,
                                                       const std::string& property_path,
                                                       const std::string& property_pretty_path)
{
    auto component_type_name = entt::get_name(component_type);
    auto component_pretty_type_name = entt::get_pretty_name(component_type);

    mark_property_as_changed(entity, component_type_name, component_pretty_type_name, property_path, property_pretty_path);
}

void prefab_override_context::mark_property_as_changed(entt::handle entity,
                                                       const std::string& component_type_name,
                                                       const std::string& component_pretty_type_name,
                                                       const std::string& property_path,
                                                       const std::string& property_pretty_path)
{
    auto prefab_root = find_prefab_root_entity(entity);
    if(prefab_root)
    {
        auto prefab_comp = prefab_root.try_get<prefab_component>();
        auto entity_uuid = get_entity_prefab_uuid(entity);

        auto& ctx = engine::context();
        auto& prefab_override_ctx = ctx.get_cached<prefab_override_context>();
        if(is_another_documents_content(entity, prefab_comp->source) ||
           exists_in_prefab(prefab_override_ctx.prefab_scene,
                            prefab_comp->source,
                            entity_uuid,
                            component_type_name,
                            property_path))
        {
            auto tokens = string_utils::tokenize(property_path, "/");
            std::string segment;

            auto type = entt::resolve(entt::hashed_string(component_type_name.c_str()));
            std::string current_path = component_type_name;
            std::string current_pretty_path = component_pretty_type_name;

            for(auto& token : tokens)
            {
                current_path += "/" + token;
            }

            auto pretty_tokens = tokens;
            if(!property_pretty_path.empty())
            {
                pretty_tokens = string_utils::tokenize(property_pretty_path, "/");
                for(auto& token : pretty_tokens)
                {
                    current_pretty_path += "/" + token;
                }
            }
            else
            {
                for(auto& token : tokens)
                {
                    // An element of a list ("points[3]") is named by the list's property.
                    const auto bracket = token.find('[');
                    const std::string name = token.substr(0, bracket);
                    const std::string element = bracket == std::string::npos ? std::string() : token.substr(bracket);
                    auto prop = type ? type.data(entt::hashed_string(name.c_str())) : entt::meta_data{};

                    if(token.starts_with("script_components["))
                    {
                        current_pretty_path += "/" + string_utils::replace(token, "script_components", "Scripts");
                    }
                    else if(prop)
                    {
                        current_pretty_path += "/" + entt::get_pretty_name(prop) + element;
                    }
                    else
                    {
                        // No reflected property of that name: the path shows as it is recorded.
                        current_pretty_path += "/" + token;
                    }

                    type = prop ? prop.type() : entt::meta_type{};
                    // Inside an element the next name is one of the element's properties.
                    if(!element.empty() && type.is_sequence_container() && type.is_template_specialization())
                    {
                        type = type.template_arg(0);
                    }
                }
            }

            prefab_comp->add_override(entity_uuid, current_path, current_pretty_path);
        }
    }


    if(component_type_name == "transform_component")
    {
        auto property_path_global = string_utils::replace(property_path, "global_transform", "local_transform");

        if(property_path_global != property_path)
        {
            mark_property_as_changed(entity, component_type_name, component_pretty_type_name, property_path_global);
        }
    }
}

namespace
{
/// The key a saved script object keeps its type under, beside its fields.
constexpr hpp::string_view SCRIPT_TYPE_KEY = "type";

/// A property an edit changed: its path below the component, and the path to show for it
/// (empty to derive it from the reflected names).
struct changed_property
{
    std::string path;
    std::string pretty_path;
};

/// The live component, by reference, from its meta type alone.
auto get_component_any(entt::handle entity, const entt::meta_type& component_type) -> entt::meta_any
{
    auto* storage = entity ? entity.registry()->storage(component_type.info().hash()) : nullptr;
    if(storage == nullptr || !storage->contains(entity.entity()))
    {
        return {};
    }
    return component_type.from_void(storage->value(entity.entity()));
}

/// Whether the inspector edits a value of this type as one field rather than showing its
/// properties as a group - the depth at which it records an override for an edit inside it.
auto is_edited_as_one_value(const entt::meta_type& type) -> bool
{
    if(!type || type.is_enum() || type.is_sequence_container() || type.is_associative_container())
    {
        return true;
    }
    if(get_inspector(engine::context(), type))
    {
        return true;
    }
    return type.data().begin() == type.data().end();
}

/// Whether a saved value differs between the two states. Absent after the edit means nothing
/// was saved for it, so there is nothing to override.
auto is_saved_value_changed(const simdjson::dom::object& before,
                            const simdjson::dom::object& after,
                            hpp::string_view key,
                            simdjson::dom::element& old_value,
                            simdjson::dom::element& new_value) -> bool
{
    if(after[key].get(new_value))
    {
        return false;
    }
    return before[key].get(old_value) || simdjson::minify(old_value) != simdjson::minify(new_value);
}

/// Whether the inspector edits a list of this type element by element, each element a row of
/// its own under its index ("points[3]").
auto is_edited_by_element(const entt::meta_type& type) -> bool
{
    return type && type.is_sequence_container() && !get_inspector(engine::context(), type);
}

void collect_changed_value(entt::meta_any& value,
                           const simdjson::dom::element& old_value,
                           const simdjson::dom::element& new_value,
                           const std::string& path,
                           std::vector<changed_property>& changed);

/**
 * @brief Collects the reflected properties whose saved value differs, as deep as the inspector goes.
 *
 * A property is matched to its saved value by its reflected name, the name the resync matches
 * an override against; a property saved under another name could not keep an override either.
 */
void collect_changed_properties(const entt::meta_any& object,
                                const simdjson::dom::object& before,
                                const simdjson::dom::object& after,
                                const std::string& path,
                                std::vector<changed_property>& changed)
{
    for(auto kvp : object.type().data())
    {
        const auto& prop = kvp.second;
        if(prop.is_const() || !entt::is_property_visible(object, prop) || entt::is_property_readonly(object, prop))
        {
            continue;
        }
        const auto name = entt::get_name(prop);
        simdjson::dom::element old_value;
        simdjson::dom::element new_value;
        if(!is_saved_value_changed(before, after, name, old_value, new_value))
        {
            continue;
        }
        const auto property_path = path.empty() ? name : path + "/" + name;
        // Saved only after the edit: the whole value is new.
        if(before[name].error() != simdjson::SUCCESS)
        {
            changed.push_back({property_path, {}});
            continue;
        }
        auto value = prop.get(object);
        collect_changed_value(value, old_value, new_value, property_path, changed);
    }
}

/// Collects the elements that differ between two saved states of a list of the same length,
/// each under its index, as deep inside the element as the inspector goes.
void collect_changed_elements(entt::meta_any& list,
                              const simdjson::dom::array& old_elements,
                              const simdjson::dom::array& new_elements,
                              const std::string& path,
                              std::vector<changed_property>& changed)
{
    auto view = list.as_sequence_container();
    std::size_t index = 0;
    auto old_it = old_elements.begin();
    for(auto new_element : new_elements)
    {
        const auto old_element = *old_it;
        if(simdjson::minify(old_element) != simdjson::minify(new_element))
        {
            auto element = view[index];
            collect_changed_value(element, old_element, new_element, path + "[" + std::to_string(index) + "]", changed);
        }
        ++old_it;
        ++index;
    }
}

/**
 * @brief Collects what differs inside one saved value, naming each change as the inspector rows
 *        do: the fields of an object the inspector shows as a group, the elements of a list whose
 *        length stayed, and otherwise the value as a whole. A list whose length changed is one
 *        change of the list.
 */
void collect_changed_value(entt::meta_any& value,
                           const simdjson::dom::element& old_value,
                           const simdjson::dom::element& new_value,
                           const std::string& path,
                           std::vector<changed_property>& changed)
{
    entt::as_derived(value);
    const auto type = value.type();
    simdjson::dom::array old_elements;
    simdjson::dom::array new_elements;
    if(is_edited_by_element(type) && !old_value.get(old_elements) && !new_value.get(new_elements))
    {
        if(old_elements.size() == new_elements.size() && value.as_sequence_container().size() == new_elements.size())
        {
            collect_changed_elements(value, old_elements, new_elements, path, changed);
            return;
        }
        changed.push_back({path, {}});
        return;
    }
    simdjson::dom::object old_object;
    simdjson::dom::object new_object;
    if(is_edited_as_one_value(type) || old_value.get(old_object) || new_value.get(new_object))
    {
        changed.push_back({path, {}});
        return;
    }
    collect_changed_properties(value, old_object, new_object, path, changed);
}

/// What a call into the override bookkeeping changed in the root's list, both directions.
auto diff_overrides(entt::handle root, const std::set<prefab_property_override_data>& before) -> prefab_override_record
{
    prefab_override_record record;
    auto* prefab_comp = root ? root.try_get<prefab_component>() : nullptr;
    if(prefab_comp == nullptr)
    {
        return record;
    }
    const auto& after = prefab_comp->local.overrides;
    record.root = entt::make_uhandle(root);
    std::set_difference(after.begin(), after.end(), before.begin(), before.end(), std::back_inserter(record.added_overrides));
    std::set_difference(before.begin(), before.end(), after.begin(), after.end(), std::back_inserter(record.removed_overrides));
    if(!record.added_overrides.empty() || !record.removed_overrides.empty())
    {
        prefab_comp->changed = true;
    }
    return record;
}

/// The saved script of @p scripts whose slot is @p slot, as the script save writes it.
auto find_saved_script_by_slot(const simdjson::dom::array& scripts, const std::string& slot, simdjson::dom::object& found)
    -> bool
{
    for(auto element : scripts)
    {
        simdjson::dom::object fields;
        std::string_view saved_slot;
        if(!element.get(fields) && !fields[SCRIPT_SLOT_KEY].get(saved_slot) && saved_slot == slot)
        {
            found = fields;
            return true;
        }
    }
    return false;
}

/// The members a script save writes for an object of a C# type, by name: its public instance fields and properties,
/// its base types' included.
using script_member_types = std::unordered_map<std::string, dotnet::type>;

auto read_script_member_types(const dotnet::type& type) -> script_member_types
{
    script_member_types members;
    for(const auto& field : type.get_fields(true))
    {
        if(field.get_visibility() == dotnet::visibility::vis_public && !field.is_static())
        {
            members.emplace(field.get_name(), field.get_type());
        }
    }
    for(const auto& prop : type.get_properties(true))
    {
        if(prop.get_visibility() == dotnet::visibility::vis_public && !prop.is_static())
        {
            members.emplace(prop.get_name(), prop.get_type());
        }
    }
    return members;
}

/// Whether values of @p type may be saved member by member: a [Serializable] class or struct, not a collection.
auto is_script_object_type(const dotnet::type& type) -> bool
{
    return type.valid() && type.is_serializable() && !type.is_enum() && !type.is_string() && !type.is_array() &&
           !type.is_list() && !type.is_dictionary();
}

/// The saved elements of an array or a List member: the container its save writes beside the element type and size.
auto get_saved_script_elements(const dotnet::type& type, const simdjson::dom::element& value, simdjson::dom::array& elements)
    -> bool
{
    simdjson::dom::object list;
    return (type.is_array() || type.is_list()) && !value.get(list) && !list[SCRIPT_LIST_ELEMENTS_KEY].get(elements);
}

/**
 * @brief Collects the parts of two saved states of a script's values that differ, named as the Inspector's rows name
 *        them: an object member by member ("settings/delay/min"), a list that kept its length element by element
 *        ("ranges[1]", "ranges[1]/min"), and anything else - a list whose length changed included - as one value.
 */
class script_value_diff
{
public:
    explicit script_value_diff(std::vector<std::string>& changed) : changed_(changed)
    {
    }

    /// The member @p key of a saved object of @p type, if its value changed.
    void compare_member(const dotnet::type& type,
                        const simdjson::dom::object& before,
                        const simdjson::dom::object& after,
                        hpp::string_view key,
                        const std::string& parent_path)
    {
        simdjson::dom::element old_value;
        simdjson::dom::element new_value;
        if(!is_saved_value_changed(before, after, key, old_value, new_value))
        {
            return;
        }
        const std::string name(key);
        const auto path = parent_path.empty() ? name : parent_path + "/" + name;
        const auto& members = get_members(type);
        const auto member = members.find(name);
        // A value the state before lacks (a null object or list then) changed as a whole; old_value holds nothing.
        const bool is_new = before[key].error() != simdjson::SUCCESS;
        if(member == members.end() || is_new)
        {
            changed_.push_back(path);
            return;
        }
        compare_value(member->second, old_value, new_value, path);
    }

private:
    /// A changed value of @p type at @p path.
    void compare_value(const dotnet::type& type,
                       const simdjson::dom::element& old_value,
                       const simdjson::dom::element& new_value,
                       const std::string& path)
    {
        simdjson::dom::object old_object;
        simdjson::dom::object new_object;
        if(get_saved_object(type, old_value, old_object) && get_saved_object(type, new_value, new_object))
        {
            for(auto member : new_object)
            {
                compare_member(type, old_object, new_object, member.key, path);
            }
            return;
        }
        simdjson::dom::array old_elements;
        simdjson::dom::array new_elements;
        if(get_saved_script_elements(type, old_value, old_elements) &&
           get_saved_script_elements(type, new_value, new_elements) && old_elements.size() == new_elements.size())
        {
            compare_elements(type.get_element_type(), old_elements, new_elements, path);
            return;
        }
        changed_.push_back(path);
    }

    /// The elements of a list of @p element_type that kept its length, each that changed.
    void compare_elements(const dotnet::type& element_type,
                          const simdjson::dom::array& before,
                          const simdjson::dom::array& after,
                          const std::string& path)
    {
        auto old_element = before.begin();
        size_t index = 0;
        for(auto new_element : after)
        {
            if(simdjson::minify(*old_element) != simdjson::minify(new_element))
            {
                compare_value(element_type, *old_element, new_element, path + "[" + std::to_string(index) + "]");
            }
            ++old_element;
            ++index;
        }
    }

    /**
     * @brief Whether a saved value of @p type was saved member by member, as the Inspector shows it, one row per
     *        member: an object of a [Serializable] class or struct whose every key names a member. The engine's own
     *        types (vectors, colors, assets) are not [Serializable], and a number in a list saves under a key that
     *        names no member of its type.
     */
    auto get_saved_object(const dotnet::type& type, const simdjson::dom::element& value, simdjson::dom::object& object)
        -> bool
    {
        if(!is_script_object_type(type) || value.get(object))
        {
            return false;
        }
        const auto& members = get_members(type);
        for(auto member : object)
        {
            if(!members.contains(std::string(member.key)))
            {
                return false;
            }
        }
        return true;
    }

    /// The members of @p type, read once per type.
    auto get_members(const dotnet::type& type) -> const script_member_types&
    {
        auto [it, is_new] = members_by_type_.try_emplace(type.get_fullname());
        if(is_new)
        {
            it->second = read_script_member_types(type);
        }
        return it->second;
    }

    std::vector<std::string>& changed_;
    std::unordered_map<std::string, script_member_types> members_by_type_;
};

/// Script values, under the path the loader checks: the script's slot, its type, then the value as the Inspector's
/// rows name it (script_value_diff) - the path the Inspector records for the same edit. Shown by the
/// script's place in the list, as the Inspector shows it. Each script is compared with the one of the same slot, so an
/// edit that also adds, removes or moves scripts compares each script with itself; a script the state before lacks
/// has no changes.
void collect_changed_script_fields(const script_component& scripts,
                                   const simdjson::dom::object& before,
                                   const simdjson::dom::object& after,
                                   std::vector<changed_property>& changed)
{
    simdjson::dom::array old_scripts;
    simdjson::dom::array new_scripts;
    if(before["script_components"].get(old_scripts) || after["script_components"].get(new_scripts))
    {
        return;
    }
    const auto& objects = scripts.get_script_components();
    std::vector<std::string> changed_values;
    script_value_diff diff(changed_values);
    for(size_t i = 0; i < objects.size(); ++i)
    {
        simdjson::dom::object old_fields;
        simdjson::dom::object new_fields;
        const auto slot = hpp::to_string(objects[i].slot);
        if(!objects[i].pinned || !find_saved_script_by_slot(old_scripts, slot, old_fields) ||
           !find_saved_script_by_slot(new_scripts, slot, new_fields))
        {
            continue;
        }
        const auto script_type = objects[i].pinned->get_object().get_type();
        changed_values.clear();
        for(auto field : new_fields)
        {
            if(field.key != SCRIPT_TYPE_KEY && field.key != SCRIPT_SLOT_KEY)
            {
                diff.compare_member(script_type, old_fields, new_fields, field.key, {});
            }
        }
        const auto type_name = script_type.get_fullname();
        for(const auto& value_path : changed_values)
        {
            changed.push_back({get_script_path(objects[i].slot, type_name) + "/" + value_path,
                               get_pretty_script_path(i, type_name) + "/" + value_path});
        }
    }
}
} // namespace

auto get_script_path(const hpp::uuid& slot, const std::string& type_name) -> std::string
{
    return "script_components" + script_slot_segment(slot) + "/" + type_name;
}

auto get_pretty_script_path(size_t index, const std::string& type_name) -> std::string
{
    return "Scripts[" + std::to_string(index) + "]/" + type_name;
}

auto prefab_override_context::save_component_state(entt::handle entity, const entt::meta_type& component_type)
    -> std::string
{
    auto exists = component_type.func("component_exists"_hs);
    auto save = component_type.func("component_save"_hs);
    if(!entity || !exists || !save || !exists.invoke({}, entity).cast<bool>())
    {
        return {};
    }
    std::stringstream stream;
    serialization::scoped_output_format format(serialization::output_format::compact);
    if(!save.invoke({}, entity, entt::forward_as_meta(stream)).cast<bool>())
    {
        return {};
    }
    return stream.str();
}

auto prefab_override_context::mark_path_changed(entt::handle entity,
                                                const entt::meta_type& component_type,
                                                const std::string& path,
                                                const std::string& pretty_path) -> prefab_override_record
{
    auto root = find_prefab_root_entity(entity);
    const auto* prefab_before = root ? root.try_get<prefab_component>() : nullptr;
    if(prefab_before == nullptr || path.empty())
    {
        return {};
    }
    // A copy, to compare the list with once the path is recorded.
    const auto overrides_before = prefab_before->local.overrides;
    mark_property_as_changed(entity, component_type, path, pretty_path);
    return diff_overrides(root, overrides_before);
}

auto prefab_override_context::mark_changed_properties(entt::handle entity,
                                                      const entt::meta_type& component_type,
                                                      const std::string& state_before) -> prefab_override_record
{
    prefab_override_record record;
    auto root = find_prefab_root_entity(entity);
    const auto* prefab_before = root ? root.try_get<prefab_component>() : nullptr;
    const auto state_after = save_component_state(entity, component_type);
    if(prefab_before == nullptr || state_before.empty() || state_after.empty())
    {
        return record;
    }
    simdjson::dom::parser before_parser;
    simdjson::dom::parser after_parser;
    simdjson::dom::object before;
    simdjson::dom::object after;
    if(before_parser.parse(state_before)["component"].get(before) ||
       after_parser.parse(state_after)["component"].get(after))
    {
        return record;
    }
    std::vector<changed_property> changed;
    const auto* scripts = entity.try_get<script_component>();
    if(scripts != nullptr && component_type == entt::resolve<script_component>())
    {
        collect_changed_script_fields(*scripts, before, after, changed);
    }
    else
    {
        collect_changed_properties(get_component_any(entity, component_type), before, after, {}, changed);
    }
    if(changed.empty())
    {
        return record;
    }
    // A copy, to compare the list with once the properties are recorded.
    const auto overrides_before = prefab_before->local.overrides;
    const auto type_name = entt::get_name(component_type);
    const auto pretty_type_name = entt::get_pretty_name(component_type);
    for(const auto& property : changed)
    {
        mark_property_as_changed(entity, type_name, pretty_type_name, property.path, property.pretty_path);
    }
    return diff_overrides(root, overrides_before);
}

auto prefab_override_context::mark_component_removed(entt::handle entity, const entt::meta_type& component_type)
    -> prefab_override_record
{
    auto root = find_prefab_root_entity(entity);
    auto* prefab_comp = root ? root.try_get<prefab_component>() : nullptr;
    const auto entity_uuid = get_entity_prefab_uuid(entity);
    if(prefab_comp == nullptr || entity_uuid.is_nil() || !component_type)
    {
        return {};
    }
    // A copy, to compare the list with once the removal is recorded.
    const auto overrides_before = prefab_comp->local.overrides;
    mark_property_as_changed(entity, component_type, {});
    return diff_overrides(root, overrides_before);
}

auto prefab_override_context::mark_script_removed(entt::handle entity,
                                                  const hpp::uuid& slot,
                                                  const std::string& type_name,
                                                  size_t index) -> prefab_override_record
{
    auto root = find_prefab_root_entity(entity);
    auto* prefab_comp = root ? root.try_get<prefab_component>() : nullptr;
    const auto entity_uuid = get_entity_prefab_uuid(entity);
    if(prefab_comp == nullptr || entity_uuid.is_nil() || slot.is_nil())
    {
        return {};
    }
    // A copy, to compare the list with once the removal is recorded.
    const auto overrides_before = prefab_comp->local.overrides;
    const auto script_type = entt::resolve<script_component>();
    const auto script_path = "script_components" + script_slot_segment(slot);
    mark_property_as_changed(entity, script_type, script_path, get_pretty_script_path(index, type_name));
    return diff_overrides(root, overrides_before);
}

void prefab_override_context::restore_overrides(const prefab_override_record& record)
{
    auto root = record.root.resolve();
    auto* prefab_comp = root ? root.try_get<prefab_component>() : nullptr;
    if(prefab_comp == nullptr)
    {
        return;
    }
    for(const auto& added : record.added_overrides)
    {
        prefab_comp->local.overrides.erase(added);
    }
    prefab_comp->local.overrides.insert(record.removed_overrides.begin(), record.removed_overrides.end());
    prefab_comp->changed = true;
}

namespace
{
/// Moves the overrides belonging to one entity out of a set, so a removal can be undone.
void take_entity_overrides(std::set<prefab_property_override_data>& from,
                           const hpp::uuid& entity_uuid,
                           std::set<prefab_property_override_data>& into)
{
    auto it = from.lower_bound(prefab_property_override_data{entity_uuid, std::string{}});
    while(it != from.end() && it->instance_path.empty() && it->entity_uuid == entity_uuid)
    {
        into.insert(*it);
        ++it;
    }
}

/**
 * @brief Records a deleted subtree on the instance that contained it, entity by entity.
 *
 * The whole subtree, not just its root: a resync recreates any record it cannot match to a
 * live entity or a removal entry, so a removal that only named the root would bring the
 * root's children back as orphans. Runs while the subtree is still alive - the caller
 * destroys it next, and the uids are unreadable after that.
 *
 * A nested instance root inside the subtree is recorded as a removed *instance*: its prefab
 * uid is the nested asset's, shared with every other instance of that prefab, so listing it
 * as an entity would read as "remove all of them". Its content is not walked - it belongs to
 * the nested asset, and removing the instance covers it. One with no instance id was added
 * where it stands; nothing will bring it back, so nothing is recorded.
 */
void mark_subtree_removed(entt::handle entity, prefab_component& container_prefab, prefab_removal_record& record)
{
    if(!entity)
    {
        return;
    }

    if(const auto* own_prefab = entity.try_get<prefab_component>())
    {
        if(!own_prefab->instance_id.is_nil())
        {
            container_prefab.remove_instance(own_prefab->instance_id);
            record.removed_instances.push_back(own_prefab->instance_id);
        }
        return;
    }

    const auto entity_uuid = prefab_override_context::get_entity_prefab_uuid(entity);
    if(!entity_uuid.is_nil())
    {
        // Captured before the removal, which drops them along with the entity.
        take_entity_overrides(container_prefab.local.overrides, entity_uuid, record.erased_overrides);

        container_prefab.remove_entity(entity_uuid);
        record.removed_entities.push_back(entity_uuid);
    }

    if(const auto* transform = entity.try_get<transform_component>())
    {
        for(auto child : transform->get_children())
        {
            mark_subtree_removed(child, container_prefab, record);
        }
    }
}
} // namespace

auto prefab_override_context::mark_entity_as_removed(entt::handle entity) -> prefab_removal_record
{
    prefab_removal_record record;

    if(!entity)
    {
        return record;
    }

    // A prefab instance being deleted is a special case twice over. find_prefab_root_entity
    // starts at the entity itself, so for an instance root it answers "you are your own
    // instance" - and recording the removal there puts it on the thing about to be destroyed.
    // The instance that has to remember is the one *containing* it.
    //
    // And it cannot be recorded by prefab uid, the way an ordinary child is: an instance root
    // carries the nested asset's uid, shared with every other instance of that prefab, so
    // "remove this one" would read as "remove all of them".
    if(const auto* own_prefab = entity.try_get<prefab_component>())
    {
        if(own_prefab->instance_id.is_nil())
        {
            // Added here rather than coming from a document. Nothing will bring it back.
            return record;
        }

        const auto* transform = entity.try_get<transform_component>();
        auto container = transform != nullptr ? find_prefab_root_entity(transform->get_parent()) : entt::handle{};
        if(container)
        {
            if(auto* container_prefab = container.try_get<prefab_component>())
            {
                container_prefab->remove_instance(own_prefab->instance_id);

                record.container = entt::make_uhandle(container);
                record.removed_instances.push_back(own_prefab->instance_id);
            }
        }
        return record;
    }

    auto prefab_root = find_prefab_root_entity(entity);
    if(prefab_root)
    {
        auto prefab_comp = prefab_root.try_get<prefab_component>();
        if(prefab_comp)
        {
            mark_subtree_removed(entity, *prefab_comp, record);
            if(!record.removed_entities.empty() || !record.removed_instances.empty())
            {
                record.container = entt::make_uhandle(prefab_root);
            }
        }
    }

    return record;
}

namespace
{
/// The instance root at or above `from` whose asset is `document` - the one whose list a
/// removal of that document's content has to be stated on.
auto find_instance_of_document_above(entt::handle from, const hpp::uuid& document) -> entt::handle
{
    if(document.is_nil())
    {
        return {};
    }
    auto current = from;
    while(current)
    {
        if(const auto* prefab_comp = current.try_get<prefab_component>())
        {
            if(prefab_comp->source.uid() == document)
            {
                return current;
            }
        }
        const auto* trans_comp = current.try_get<transform_component>();
        current = trans_comp != nullptr ? trans_comp->get_parent() : entt::handle{};
    }
    return {};
}

/// Makes a subtree moved out of `source_root` this scene's content: ids and slots dropped, and
/// the removal stated on whichever instance supplied each part, so its replay leaves the hole.
void strip_moved_subtree(entt::handle node, entt::handle source_root, prefab_reparent_record& record)
{
    if(!node)
    {
        return;
    }
    if(auto* nested_prefab = node.try_get<prefab_component>())
    {
        // A nested instance: its slot was its placer's. Its content stays its own.
        if(!nested_prefab->instance_id.is_nil())
        {
            auto placer = find_instance_of_document_above(source_root, nested_prefab->instance_document);
            std::vector<hpp::uuid> chain;
            if(placer && instance_path_between(placer, source_root, chain))
            {
                placer.get<prefab_component>().local.remove_instance(chain, nested_prefab->instance_id);
                placer.get<prefab_component>().changed = true;
                record.removals.push_back({entt::make_uhandle(placer), {chain, nested_prefab->instance_id}, true});
            }
            record.stripped_slots.push_back({entt::make_uhandle(node),
                                             nested_prefab->instance_id,
                                             nested_prefab->instance_document});
            nested_prefab->instance_id = {};
            nested_prefab->instance_document = {};
        }
        return;
    }
    if(const auto* id_comp = node.try_get<prefab_id_component>())
    {
        auto owner = find_instance_of_document_above(source_root, id_comp->document);
        std::vector<hpp::uuid> chain;
        if(owner && instance_path_between(owner, source_root, chain))
        {
            owner.get<prefab_component>().local.remove_entity(chain, id_comp->id);
            owner.get<prefab_component>().changed = true;
            record.removals.push_back({entt::make_uhandle(owner), {chain, id_comp->id}, false});
        }
        record.stripped_ids.emplace_back(entt::make_uhandle(node), *id_comp);
        node.remove<prefab_id_component>();
    }
    if(const auto* trans_comp = node.try_get<transform_component>())
    {
        for(auto child : trans_comp->get_children())
        {
            strip_moved_subtree(child, source_root, record);
        }
    }
}
} // namespace

auto prefab_override_context::mark_entity_reparented(entt::handle entity, entt::handle old_parent, entt::handle new_parent)
    -> prefab_reparent_record
{
    prefab_reparent_record record;
    if(!entity)
    {
        return record;
    }
    auto source_root = find_prefab_root_entity(old_parent);
    auto target_root = find_prefab_root_entity(new_parent);
    if(!source_root)
    {
        // From outside any instance (or from an authoring root's own content): nothing
        // restates where it was.
        return record;
    }
    if(source_root == target_root)
    {
        // Within one instance. The prefab restates the old parent and the placement relative to
        // it; both are this scene's now. A top-level instance's placement is the scene's already.
        if(is_top_level_instance_root(entity))
        {
            return record;
        }
        auto override_root = find_prefab_root_entity(entity);
        auto* prefab_comp = override_root ? override_root.try_get<prefab_component>() : nullptr;
        const auto entity_uuid = get_entity_prefab_uuid(entity);
        if(prefab_comp == nullptr || entity_uuid.is_nil())
        {
            return record;
        }
        // A copy, to compare the list with once the parent and placement are recorded.
        const auto overrides_before = prefab_comp->local.overrides;
        prefab_comp->add_override(entity_uuid, "transform_component/parent", "Transform/Parent");
        prefab_comp->add_override(entity_uuid,
                                  "transform_component/local_transform/position",
                                  "Transform/Local Transform/Position");
        prefab_comp->add_override(entity_uuid,
                                  "transform_component/local_transform/rotation",
                                  "Transform/Local Transform/Rotation");
        auto changes = diff_overrides(override_root, overrides_before);
        record.override_root = entt::make_uhandle(override_root);
        record.added_overrides = std::move(changes.added_overrides);
        record.removed_overrides = std::move(changes.removed_overrides);
        prefab_comp->changed = true;
        return record;
    }
    // Out of the instance that supplied it, to anywhere else.
    strip_moved_subtree(entity, source_root, record);
    return record;
}

void prefab_override_context::restore_entity_reparent(const prefab_reparent_record& record)
{
    for(const auto& removal : record.removals)
    {
        auto root = removal.root.resolve();
        auto* prefab_comp = root ? root.try_get<prefab_component>() : nullptr;
        if(prefab_comp == nullptr)
        {
            continue;
        }
        if(removal.is_instance)
        {
            prefab_comp->local.restore_instance(removal.target.instance_path, removal.target.id);
        }
        else
        {
            prefab_comp->local.restore_entity(removal.target.instance_path, removal.target.id);
        }
        prefab_comp->changed = true;
    }
    for(const auto& [handle, id_comp] : record.stripped_ids)
    {
        if(auto entity = handle.resolve())
        {
            entity.emplace_or_replace<prefab_id_component>(id_comp);
        }
    }
    for(const auto& slot : record.stripped_slots)
    {
        auto root = slot.root.resolve();
        auto* prefab_comp = root ? root.try_get<prefab_component>() : nullptr;
        if(prefab_comp == nullptr)
        {
            continue;
        }
        prefab_comp->instance_id = slot.instance_id;
        prefab_comp->instance_document = slot.instance_document;
    }
    if(auto override_root = record.override_root.resolve())
    {
        if(auto* prefab_comp = override_root.try_get<prefab_component>())
        {
            for(const auto& added : record.added_overrides)
            {
                prefab_comp->local.overrides.erase(added);
            }
            prefab_comp->local.overrides.insert(record.removed_overrides.begin(), record.removed_overrides.end());
            prefab_comp->changed = true;
        }
    }
}

void prefab_override_context::restore_entity_removal(const prefab_removal_record& record)
{
    auto container = record.container.resolve();
    if(!container)
    {
        return;
    }

    auto* prefab_comp = container.try_get<prefab_component>();
    if(prefab_comp == nullptr)
    {
        return;
    }

    for(const auto& removed : record.removed_instances)
    {
        prefab_comp->local.restore_instance({}, removed);
    }

    for(const auto& removed : record.removed_entities)
    {
        prefab_comp->local.restore_entity({}, removed);
    }

    prefab_comp->local.overrides.insert(record.erased_overrides.begin(), record.erased_overrides.end());
}

auto prefab_override_context::exists_in_prefab(scene& cache_scene,
                                               const asset_handle<prefab>& prefab,
                                               hpp::uuid entity_uuid,
                                               const std::string& component_type,
                                               const std::string& property_path) -> bool
{
    if(!prefab)
    {
        return false;
    }

    if(entity_uuid.is_nil())
    {
        return false;
    }

    auto etype = entt::resolve(entt::hashed_string(component_type.c_str()));
    if(!etype)
    {
        return false;
    }
    auto method = etype.func("component_exists"_hs);
    if(!method)
    {
        return false;
    }

    struct prefab_version_t
    {
        uintptr_t version{};
    };

    entt::handle instance;
    auto view = cache_scene.registry->view<prefab_component, prefab_version_t>();
    view.each(
        [&](auto e, auto&& comp, auto&& version)
        {
            if(comp.source == prefab && version.version == prefab.version())
            {
                instance = cache_scene.create_handle(e);
            }
        });
    if(!instance)
    {
        // A prefab this build does not load cannot say what it holds, and is not loaded on every edit to find
        // out. The instance's content came from it, so an edit there is an override: the engine that reads the
        // prefab drops it if the content is gone, where an edit kept as this scene's content would be replaced by
        // that engine's next sync.
        if(!find_document_problem(prefab).empty())
        {
            return true;
        }
        cache_scene.unload();
        instance = cache_scene.instantiate(prefab);
        if(!instance)
        {
            return false;
        }
        instance.emplace<prefab_version_t>(prefab.version());
    }

    auto entity = scene::find_entity_by_prefab_uuid(instance, entity_uuid);
    if(!entity)
    {
        return false;
    }

    auto result = method.invoke({}, entity);

    bool exists = result.cast<bool>();
    if(!exists)
    {
        return false;
    }

    if(etype == entt::resolve<script_component>())
    {
        const auto* script_comp = entity.try_get<script_component>();
        const auto slot = parse_script_slot(property_path);
        if(script_comp != nullptr && slot)
        {
            return script_comp->get_script_component_by_slot(*slot).pinned != nullptr;
        }
    }

    return true;
}

auto get_inspector(rtti::context& ctx, const entt::meta_type& type) -> std::shared_ptr<inspector>
{
    auto& registry = ctx.get_cached<inspector_registry>();
    auto it = registry.type_map.find(type.info().index());
    if(it == registry.type_map.end())
    {
        return nullptr;
    }

    return it->second;
}


namespace
{
/// The sibling array `prop` names to draw under its elements, read for this frame.
auto make_array_pairing(const entt::meta_any& object, const meta_any_proxy& var_proxy, const entt::meta_data& prop)
    -> hpp::optional<array_pairing>
{
    const auto paired_name = entt::get_attribute_as<std::string>(prop, PAIRED_PROPERTY_ATTRIBUTE);
    if(paired_name.empty())
    {
        return hpp::nullopt;
    }
    const auto paired_prop = object.type().data(entt::hashed_string{paired_name.c_str()});
    if(!paired_prop)
    {
        return hpp::nullopt;
    }
    array_pairing pairing{paired_prop.get(object), make_property_proxy(var_proxy, paired_prop), paired_prop};
    if(!pairing.var.type().is_sequence_container())
    {
        return hpp::nullopt;
    }
    return pairing;
}

/// Whether another property of `type` draws `prop` in its own row: under its elements (PAIRED_PROPERTY_ATTRIBUTE), or
/// as its checkbox (TOGGLE_PROPERTY_ATTRIBUTE).
auto is_drawn_by_sibling(const entt::meta_type& type, const entt::meta_data& prop) -> bool
{
    const auto name = entt::get_name(prop);
    for(auto kvp : type.data())
    {
        if(entt::get_attribute_as<std::string>(kvp.second, PAIRED_PROPERTY_ATTRIBUTE) == name ||
           entt::get_attribute_as<std::string>(kvp.second, TOGGLE_PROPERTY_ATTRIBUTE) == name)
        {
            return true;
        }
    }
    return false;
}

/// get_row_toggle's answer.
row_toggle* drawn_row_toggle = nullptr;

/// How deep the inspector's filter looks into a property's values, and how many elements of an array it reads. A
/// component's material rows are five steps down: model, instance list, instance, its material, the material's rows.
constexpr int FILTER_SEARCH_DEPTH = 8;
constexpr std::size_t FILTER_SEARCH_ELEMENTS = 64;

auto get_filter(rtti::context& ctx) -> inspector_filter&
{
    return ctx.get_cached<inspector_context>().filter;
}

/// While alive, the rows drawn are a list of their own: a header on its first row has no rows above it.
class property_rows_scope
{
public:
    explicit property_rows_scope(rtti::context& ctx)
        : rows_top_y_(ctx.get_cached<inspector_context>().rows_top_y)
        , outer_rows_top_y_(rows_top_y_)
    {
        rows_top_y_ = ImGui::GetCursorPosY();
    }

    ~property_rows_scope()
    {
        rows_top_y_ = outer_rows_top_y_;
    }

    property_rows_scope(const property_rows_scope&) = delete;
    auto operator=(const property_rows_scope&) -> property_rows_scope& = delete;

private:
    float& rows_top_y_;
    float outer_rows_top_y_{};
};

/// A title row in the property list being drawn: after a blank line, unless it is the list's first row.
void draw_header_row(rtti::context& ctx, const std::string& text)
{
    draw_property_header(text, ImGui::GetCursorPosY() > ctx.get_cached<inspector_context>().rows_top_y);
}

/// Calls visit with each reflected property of `value`'s type that the inspector draws, its bases' first, until visit
/// returns false. Returns whether it visited them all.
auto for_each_reflected_property(const entt::meta_any& value,
                                 const entt::meta_type& type,
                                 const std::function<bool(const entt::meta_data&)>& visit) -> bool
{
    for(auto base : type.base())
    {
        if(!for_each_reflected_property(value, base.second, visit))
        {
            return false;
        }
    }
    for(auto kvp : type.data())
    {
        if(entt::is_property_visible(value, kvp.second) && !visit(kvp.second))
        {
            return false;
        }
    }
    return true;
}

auto contains_name(rtti::context& ctx, entt::meta_any value, const std::string& text, int depth) -> bool;

/// Whether one of the reflected properties of `value`, or what one of them holds, has a name holding the text. A
/// component's properties are its rows even when an inspector of its own draws them. A property counts by its
/// group's name too (the "group" attribute): a group whose name holds the text shows whole (match_group_filter).
auto contains_name_in_properties(rtti::context& ctx, entt::meta_any value, const std::string& text, int depth) -> bool
{
    bool found = false;
    for_each_reflected_property(value,
                                value.type(),
                                [&](const entt::meta_data& prop)
                                {
                                    found = holds_text(entt::get_pretty_name(prop), text) ||
                                            holds_text(entt::get_attribute_as<std::string>(prop, "group"), text) ||
                                            contains_name(ctx, prop.get(value), text, depth - 1);
                                    return !found;
                                });
    return found;
}

/// Whether `value` holds a property whose name holds the text: in its reflected properties and theirs, in the
/// elements of an array, and in the rows of a block. Another inspector's value is one widget, with nothing inside,
/// and so is an enum: its enumerators are the choices of its combo, each one a value of the enum again.
auto contains_name(rtti::context& ctx, entt::meta_any value, const std::string& text, int depth) -> bool
{
    if(depth <= 0 || !value)
    {
        return false;
    }
    entt::as_derived(value);
    const auto type = value.type();
    if(const auto value_inspector = get_inspector(ctx, type))
    {
        return value_inspector->is_block() && (value_inspector->holds_row_name(value, text) ||
                                               contains_name(ctx, value_inspector->get_rows_object(value), text, depth - 1));
    }
    if(type.is_enum())
    {
        return false;
    }
    if(type.is_sequence_container())
    {
        std::size_t visited = 0;
        for(auto element : value.as_sequence_container())
        {
            if(visited++ >= FILTER_SEARCH_ELEMENTS)
            {
                break;
            }
            if(contains_name(ctx, element, text, depth - 1))
            {
                return true;
            }
        }
        return false;
    }
    return contains_name_in_properties(ctx, value, text, depth);
}

auto contains_overridden_block(rtti::context& ctx, entt::meta_any value, int depth) -> bool;

/// Whether one of the reflected properties of `value` holds a block drawing overridden values, as
/// contains_name_in_properties looks.
auto contains_overridden_block_in_properties(rtti::context& ctx, entt::meta_any value, int depth) -> bool
{
    bool found = false;
    for_each_reflected_property(value,
                                value.type(),
                                [&](const entt::meta_data& prop)
                                {
                                    found = contains_overridden_block(ctx, prop.get(value), depth - 1);
                                    return !found;
                                });
    return found;
}

/// Whether `value` holds a block drawing values something overrides (a model's material instances). It looks inside
/// values as contains_name does.
auto contains_overridden_block(rtti::context& ctx, entt::meta_any value, int depth) -> bool
{
    if(depth <= 0 || !value)
    {
        return false;
    }
    entt::as_derived(value);
    const auto type = value.type();
    if(const auto value_inspector = get_inspector(ctx, type))
    {
        return value_inspector->is_block() && value_inspector->has_overridden_rows(value);
    }
    if(type.is_enum())
    {
        return false;
    }
    if(type.is_sequence_container())
    {
        std::size_t visited = 0;
        for(auto element : value.as_sequence_container())
        {
            if(visited++ >= FILTER_SEARCH_ELEMENTS)
            {
                break;
            }
            if(contains_overridden_block(ctx, element, depth - 1))
            {
                return true;
            }
        }
        return false;
    }
    return contains_overridden_block_in_properties(ctx, value, depth);
}

/// Whether the inspected prefab instance overrides `component_path`, something under it, or something it is in.
auto is_prefab_override_touching(rtti::context& ctx, const std::string& component_path) -> bool
{
    const auto& override_ctx = ctx.get_cached<prefab_override_context>();
    if(!override_ctx.is_active || !override_ctx.prefab_root_entity)
    {
        return false;
    }
    const auto* prefab = override_ctx.prefab_root_entity.try_get<prefab_component>();
    return prefab != nullptr && prefab->has_override_touching(override_ctx.path_context.get_entity_uuid(), component_path);
}

/// Whether the value at `component_path` is overridden, or holds a block drawing overridden values. Inside a scope of
/// marks (a settings profile, a material instance's slot) the marks alone say it: a prefab instance overrides a slot as
/// one value, and the slot's rows show the instance's own overrides.
auto is_overridden_value(rtti::context& ctx, const std::string& component_path, const entt::meta_any& value) -> bool
{
    const auto& marks = ctx.get_cached<property_override_view>();
    const bool is_marked = marks.is_active() ? marks.get_current_mark() != override_mark::none
                                             : is_prefab_override_touching(ctx, component_path);
    return is_marked || contains_overridden_block(ctx, value, FILTER_SEARCH_DEPTH);
}

/// The filter match of `prop`, whose segment the override contexts have just taken: a property drawing its sibling's
/// elements (PAIRED_PROPERTY_ATTRIBUTE) or its checkbox (TOGGLE_PROPERTY_ATTRIBUTE) answers for them too.
auto match_property_filter(rtti::context& ctx, entt::meta_any& object, const entt::meta_data& prop) -> filter_match
{
    const auto& filter = get_filter(ctx);
    filter_match match{};
    if(!filter.is_active())
    {
        return match;
    }
    const auto pairing = make_array_pairing(object, {}, prop);
    const auto toggle = find_toggle_property(object.type(), prop);
    if(!filter.text.empty() && filter.matched_ancestors == 0)
    {
        match.is_whole = holds_text(entt::get_pretty_name(prop), filter.text) ||
                         (toggle && holds_text(entt::get_pretty_name(toggle), filter.text));
        const bool has_inner_match =
            contains_name(ctx, prop.get(object), filter.text, FILTER_SEARCH_DEPTH) ||
            (pairing && contains_name(ctx, pairing->var, filter.text, FILTER_SEARCH_DEPTH));
        if(!match.is_whole && !has_inner_match)
        {
            match.is_shown = false;
            return match;
        }
    }
    if(filter.only_overridden)
    {
        const auto& override_ctx = ctx.get_cached<prefab_override_context>();
        const std::string path = override_ctx.path_context.get_current_path_with_component_type();
        bool is_overridden = is_overridden_value(ctx, path, prop.get(object));
        const auto is_sibling_overridden = [&](const entt::meta_data& sibling, const entt::meta_any& value)
        {
            const std::string name = entt::get_name(prop);
            const std::string sibling_path =
                path.substr(0, path.size() - std::min(path.size(), name.size())) + entt::get_name(sibling);
            return is_overridden_value(ctx, sibling_path, value);
        };
        if(pairing)
        {
            is_overridden = is_overridden || is_sibling_overridden(pairing->prop, pairing->var);
        }
        if(toggle)
        {
            is_overridden = is_overridden || is_sibling_overridden(toggle, toggle.get(object));
        }
        match.is_shown = is_overridden;
    }
    return match;
}

/// Whether the filter shows `prop` of `object`, read with the property's segment taken as inspect_property takes it.
auto is_property_shown(rtti::context& ctx, entt::meta_any& object, const entt::meta_data& prop) -> bool
{
    auto& override_ctx = ctx.get_cached<prefab_override_context>();
    auto& profile_overrides = ctx.get_cached<property_override_view>();
    const std::string name = entt::get_name(prop);
    override_ctx.push_segment(name, entt::get_pretty_name(prop));
    profile_overrides.push_segment(name);
    const bool is_shown = match_property_filter(ctx, object, prop).is_shown;
    profile_overrides.pop_segment();
    override_ctx.pop_segment();
    return is_shown;
}

/// Whether one of a group's properties sets the attribute: the attributes of a group (the "group" attribute) ride on
/// its properties.
auto has_group_attribute(const std::vector<entt::meta_data>& props, const char* name) -> bool
{
    return std::any_of(props.begin(),
                       props.end(),
                       [name](const entt::meta_data& prop)
                       {
                           return entt::get_attribute_as<bool>(prop, name);
                       });
}

/// The filter match of a group of `object`'s properties (the "group" attribute): shown whole when its name holds the
/// text, otherwise shown when one of its properties is.
auto match_group_filter(rtti::context& ctx,
                        entt::meta_any& object,
                        const std::string& name,
                        const std::vector<entt::meta_data>& props) -> filter_match
{
    const auto& filter = get_filter(ctx);
    filter_match match{};
    if(!filter.is_active())
    {
        return match;
    }
    match.is_whole = !filter.text.empty() && filter.matched_ancestors == 0 && holds_text(name, filter.text);
    // Within a whole match only the overridden toggle still picks among the properties.
    const inspector_filter_whole_scope whole(ctx, match.is_whole);
    match.is_shown = std::any_of(props.begin(),
                                 props.end(),
                                 [&](const entt::meta_data& prop)
                                 {
                                     return is_property_shown(ctx, object, prop);
                                 });
    return match;
}
} // namespace

auto match_component_filter(rtti::context& ctx,
                            entt::meta_any component,
                            const std::string& pretty_name,
                            const std::string& type_name) -> filter_match
{
    const auto& filter = get_filter(ctx);
    filter_match match{};
    if(!filter.is_active())
    {
        return match;
    }
    if(!filter.text.empty())
    {
        match.is_whole = holds_text(pretty_name, filter.text);
        if(!match.is_whole && !contains_name_in_properties(ctx, component, filter.text, FILTER_SEARCH_DEPTH))
        {
            match.is_shown = false;
            return match;
        }
    }
    if(filter.only_overridden)
    {
        match.is_shown = is_prefab_override_touching(ctx, type_name) ||
                         contains_overridden_block_in_properties(ctx, component, FILTER_SEARCH_DEPTH);
    }
    return match;
}

auto holds_text(const std::string& name, const std::string& lowercase_text) -> bool
{
    std::string lowercase_name = name;
    std::transform(lowercase_name.begin(),
                   lowercase_name.end(),
                   lowercase_name.begin(),
                   [](unsigned char c)
                   {
                       return static_cast<char>(std::tolower(c));
                   });
    return lowercase_name.find(lowercase_text) != std::string::npos;
}

auto match_row_filter(rtti::context& ctx, const std::string& name) -> filter_match
{
    const auto& filter = get_filter(ctx);
    filter_match match{};
    if(!filter.is_active())
    {
        return match;
    }
    if(!filter.text.empty() && filter.matched_ancestors == 0)
    {
        match.is_whole = holds_text(name, filter.text);
        match.is_shown = match.is_whole;
    }
    if(match.is_shown && filter.only_overridden)
    {
        const auto& override_ctx = ctx.get_cached<prefab_override_context>();
        match.is_shown = is_overridden_value(ctx, override_ctx.path_context.get_current_path_with_component_type(), {});
    }
    return match;
}

inspector_filter_whole_scope::inspector_filter_whole_scope(rtti::context& ctx, bool is_whole)
{
    auto& filter = get_filter(ctx);
    if(is_whole && filter.is_active())
    {
        filter_ = &filter;
        ++filter_->matched_ancestors;
    }
}

inspector_filter_whole_scope::~inspector_filter_whole_scope()
{
    if(filter_ != nullptr)
    {
        --filter_->matched_ancestors;
    }
}

void open_next_node_while_filtering()
{
    auto& ctx = engine::context();
    if(ctx.has<inspector_context>() && get_filter(ctx).is_active())
    {
        ImGui::SetNextItemOpen(true, ImGuiCond_Always);
    }
}

/// Writes a pasted value, JSON as the MCP tools read it, into @p value: an edit for inspect_property to record.
auto paste_property_value(rtti::context& ctx, entt::meta_any& value, const std::string& value_json, const std::string& name)
    -> inspect_result
{
    inspect_result result{};
    simdjson::dom::parser parser;
    simdjson::dom::element element;
    std::string error;
    if(parser.parse(value_json).get(element) || !mcp::meta_value_from_json(ctx, element, value, error))
    {
        APPLOG_WARNING("The clipboard holds no value {} can take: {}", name, error.empty() ? "it is not one value." : error);
        return result;
    }
    result.changed = true;
    result.edit_finished = true;
    return result;
}

auto find_toggle_property(const entt::meta_type& type, const entt::meta_data& prop) -> entt::meta_data
{
    const auto name = entt::get_attribute_as<std::string>(prop, TOGGLE_PROPERTY_ATTRIBUTE);
    return name.empty() ? entt::meta_data{} : type.data(entt::hashed_string{name.c_str()});
}

auto get_row_toggle() -> row_toggle*
{
    return drawn_row_toggle;
}

namespace
{
/// The path of @p toggle_prop, the checkbox of the row drawn now, as its saved document names it.
auto get_toggle_row_path(prefab_override_context& override_ctx, const entt::meta_data& toggle_prop) -> std::string
{
    const sibling_row_path_scope path(override_ctx, toggle_prop);
    return override_ctx.get_row_path();
}

/// The checkbox of a row, @p toggle_prop of @p object. A click on it changes @p is_on.
void draw_row_toggle(const entt::meta_data& toggle_prop, bool& is_on, bool is_readonly)
{
    ImGui::BeginDisabled(is_readonly);
    ImGui::Checkbox("##toggle", &is_on);
    ImGui::EndDisabled();
    ImGui::DrawItemActivityOutline();
    ImGui::SetItemTooltipEx("%s", entt::get_attribute_as<std::string>(toggle_prop, "tooltip").c_str());
}

/// The value of a row with a checkbox: the checkbox, which changes @p is_on, then @p value.
auto inspect_toggled_value(rtti::context& ctx,
                           const meta_any_proxy& object_proxy,
                           const entt::meta_data& toggle_prop,
                           bool& is_on,
                           entt::meta_any& value,
                           const meta_any_proxy& value_proxy,
                           const var_info& info,
                           const entt::meta_custom& custom) -> inspect_result
{
    const float width = ImGui::CalcItemWidth();
    const float spacing = ImGui::GetStyle().ItemInnerSpacing.x;
    row_toggle toggle{is_on};
    draw_row_toggle(toggle_prop, is_on, info.read_only);
    focus_row_on_undo_redo(ctx, make_property_proxy_name(object_proxy.impl->name, toggle_prop));
    ImGui::SameLine(0.0f, spacing);

    const inspected_context_scope<row_toggle*> drawn(drawn_row_toggle, &toggle);
    ImGui::PushItemWidth(std::max(width - ImGui::GetFrameHeight() - spacing, 1.0f));
    const auto result = inspect_var(ctx, value, value_proxy, info, custom);
    ImGui::PopItemWidth();
    is_on = is_on || toggle.is_turned_on;
    return result;
}

/// The rows of a sub-object without an inspector of its own; @p drawer, if any, takes over the ones it knows.
auto inspect_sub_object(rtti::context& ctx,
                        entt::meta_any& var,
                        const meta_any_proxy& var_proxy,
                        const var_info& info,
                        const entt::meta_custom& custom,
                        const sub_object_drawer& drawer) -> inspect_result
{
    if(!drawer)
    {
        return inspect_var(ctx, var, var_proxy, info, custom);
    }
    return inspect_var_properties(ctx,
                                  var,
                                  var_proxy,
                                  info,
                                  custom,
                                  [&](entt::meta_any& object, const entt::meta_data& prop, inspect_result& result)
                                  {
                                      return drawer(object, var_proxy, prop, result);
                                  });
}
} // namespace

auto inspect_var_sub_objects(rtti::context& ctx,
                             entt::meta_any& var,
                             const meta_any_proxy& var_proxy,
                             const var_info& info,
                             const entt::meta_custom& custom,
                             const sub_object_drawer& drawer) -> inspect_result
{
    return inspect_var_properties(ctx,
                                  var,
                                  var_proxy,
                                  info,
                                  custom,
                                  [&](entt::meta_any& object, const entt::meta_data& prop, inspect_result& result)
                                  {
                                      result |= inspect_property(ctx, object, var_proxy, prop, drawer);
                                      return true;
                                  });
}

auto write_property(rtti::context& ctx,
                    entt::meta_any& object,
                    const meta_any_proxy& object_proxy,
                    const entt::meta_data& prop,
                    const entt::meta_any& value) -> inspect_result
{
    const auto old_value = prop.get(object);
    if(old_value == value || !prop.set(object, value))
    {
        return {};
    }
    auto& override_ctx = ctx.get_cached<prefab_override_context>();
    override_ctx.push_segment(entt::get_name(prop), entt::get_pretty_name(prop));
    auto prop_proxy = make_property_proxy(object_proxy, prop);
    inspect_result edit{};
    edit.changed = true;
    add_property_action(ctx, override_ctx, edit, prop_proxy, old_value, value, prop.custom());
    override_ctx.pop_segment();
    return edit;
}

auto write_sibling_property(rtti::context& ctx,
                            entt::meta_any& object,
                            const meta_any_proxy& object_proxy,
                            const entt::meta_data& sibling,
                            const entt::meta_any& value) -> inspect_result
{
    auto& override_ctx = ctx.get_cached<prefab_override_context>();
    const prefab_override_path_cut_scope object_path(override_ctx, get_row_object_depth(override_ctx));
    return write_property(ctx, object, object_proxy, sibling, value);
}

auto inspect_property(rtti::context& ctx,
                      entt::meta_any& object,
                      const meta_any_proxy& var_proxy,
                      const entt::meta_data& prop,
                      const sub_object_drawer& drawer,
                      const property_value_drawer& draw_value) -> inspect_result
{
    if(!entt::is_property_visible(object, prop))
    {
        return {};
    }

    inspect_result result{};
    auto prop_var = prop.get(object);
    entt::as_derived(prop_var);

    auto prop_old_var = prop.get(object);
    bool is_readonly = prop.is_const() || entt::is_property_readonly(object, prop);

    auto prop_type = prop_var.type();

    bool is_flattable = entt::is_property_flattable(object, prop);
    bool is_array = prop_type.is_sequence_container();
    bool is_associative_container = prop_type.is_associative_container();
    bool is_container = is_array || is_associative_container;
    bool is_enum = prop_type.is_enum();
    auto prop_inspector = draw_value ? nullptr : get_inspector(ctx, prop_type);

    auto prop_name = entt::get_name(prop);
    auto pretty_name = entt::get_pretty_name(prop);

    is_readonly |= ImGui::IsReadonly();

    var_info info;
    info.read_only = is_readonly;
    info.is_property = true;

    // Push property name to path context for flattable properties too
    auto& override_ctx = ctx.get_cached<prefab_override_context>();
    override_ctx.push_segment(prop_name, pretty_name);
    auto& profile_overrides = ctx.get_cached<property_override_view>();
    profile_overrides.push_segment(prop_name);
    // The inspector's filter: a property without a match is not drawn; one whose name matched is drawn whole.
    const filter_match match = match_property_filter(ctx, object, prop);
    if(!match.is_shown)
    {
        profile_overrides.pop_segment();
        override_ctx.pop_segment();
        return {};
    }
    const inspector_filter_whole_scope whole_match(ctx, match.is_whole);
    // A section title above the property, as C#'s [Header] draws one. Above a sub-object, it takes the place of the
    // sub-object's own title.
    const auto header = entt::get_attribute_as<std::string>(prop, "header");
    if(!header.empty())
    {
        draw_header_row(ctx, header);
    }
    // What the row's value asks the object's inspector about, the row's notes among it.
    const current_row_scope current_row(object.base().data(), prop_name, prop_var.base().data());
    // A setting every profile shares is edited in the project settings, not in a profile.
    is_readonly |= profile_overrides.is_current_shared();
    info.read_only = is_readonly;

    ImGui::PushReadonly(is_readonly);

    if(prop_inspector)
    {
        prop_inspector->before_inspect(prop, object);
    }

    auto prop_proxy = make_property_proxy(var_proxy, prop);

    const auto toggle = prop_inspector ? find_toggle_property(object.type(), prop) : entt::meta_data{};
    const bool was_on = !toggle || toggle.get(object).cast<bool>();
    bool is_on = was_on;
    // An edit of a value that is off turns it on: one undo step of both.
    const editing_manager::undo_group one_step(was_on ? nullptr : &ctx.get_cached<editing_manager>());
    // It turns the value on for the other selected entities as well, also when it is on for the drawn one already.
    const bool carries_toggle = toggle && was_on && multi_edit::covers_edit();
    const multi_edit::carried_row_scope toggle_row(carries_toggle ? get_toggle_row_path(override_ctx, toggle)
                                                                  : std::string{});

    {
        if(draw_value)
        {
            property_layout layout(prop, object);
            result |= draw_value(prop_var);
            current_row_scope::draw_notes();
        }
        else if(is_array)
        {
            auto pairing = make_array_pairing(object, var_proxy, prop);
            result |= inspect_array(ctx, prop_var, prop_proxy, prop, info, prop.custom(), pairing ? &*pairing : nullptr);
        }
        else if(is_associative_container)
        {
            result |= inspect_associative_container(ctx, prop_var, prop_proxy, prop, info, prop.custom());
        }
        else if(is_enum)
        {
            property_layout layout(prop, object);
            result |= inspect_enum(ctx, prop_var, prop_proxy, info);
            current_row_scope::draw_notes();
        }
        else
        {
            if(prop_inspector)
            {
                result |= toggle ? inspect_toggled_value(ctx,
                                                         var_proxy,
                                                         toggle,
                                                         is_on,
                                                         prop_var,
                                                         prop_proxy,
                                                         info,
                                                         prop.custom())
                                 : inspect_var(ctx, prop_var, prop_proxy, info, prop.custom());
                current_row_scope::draw_notes();
            }
            // A sub-object: a section titled with its name by default, a foldout when it is "foldable" (folded at
            // first when also "collapsed"), its rows joining the list untitled when it is "flattable".
            else if(entt::get_attribute_as<bool>(prop, "foldable"))
            {

                property_layout_group group(pretty_name);

                ImGui::SetNextItemOpen(!entt::get_attribute_as<bool>(prop, "collapsed"), ImGuiCond_Appearing);
                open_next_node_while_filtering();
                ImGui::AlignTextToFramePadding();
                ImGui::BeginGroup();
                const float header_x = ImGui::GetCursorScreenPos().x;

                ImGui::PushFont(ImGui::Font::SemiBold);
                bool open = ImGui::TreeNodeEx(pretty_name.c_str(), ImGuiTreeNodeFlags_SpanAvailWidth);
                // bool open = ImGui::CollapsingSection(pretty_name.c_str(), ImGuiTreeNodeFlags_SpanAvailWidth);
                ImGui::PopFont();
                if(open)
                {
                    ImGui::TreePush(pretty_name.c_str());
                    ImGui::PushID(pretty_name.c_str());
                    {
                        const container_widgets::body_frame body(header_x);
                        result |= inspect_sub_object(ctx, prop_var, prop_proxy, info, prop.custom(), drawer);
                    }
                    ImGui::PopID();

                    ImGui::TreePop();
                    ImGui::TreePop();
                }
                ImGui::EndGroup();
            }
            else
            {
                if(!is_flattable && header.empty())
                {
                    draw_header_row(ctx, pretty_name);
                }
                ImGui::PushID(pretty_name.c_str());

                result |= inspect_sub_object(ctx, prop_var, prop_proxy, info, prop.custom(), drawer);

                ImGui::PopID();
            }
        }
    }

    if(!is_readonly)
    {
        if(auto pasted = take_property_paste(object.base().data(), prop))
        {
            result |= paste_property_value(ctx, prop_var, *pasted, pretty_name);
        }
        is_on = is_on || result.changed;
        if(result.changed)
        {

            add_property_action(ctx, override_ctx, result, prop_proxy, prop_old_var, prop_var, prop.custom());
        }
        if(is_on != was_on)
        {
            result |= write_sibling_property(ctx, object, var_proxy, toggle, entt::meta_any{is_on});
            result.edit_finished = true;
        }

        focus_row_on_undo_redo(ctx, prop_proxy.impl->name);
    }

    // ImGui::PopEnabled();
    ImGui::PopReadonly();

    if(prop_inspector)
    {
        prop_inspector->after_inspect(prop, object);
    }

    profile_overrides.pop_segment();
    override_ctx.pop_segment();

    return result;
}

auto inspect_enum(rtti::context& ctx, entt::meta_any& var, const meta_any_proxy& var_proxy, const var_info& info) -> inspect_result
{
    auto edited = var;
    if(!edited.allow_cast<int64_t>())
    {
        return {};
    }
    auto current_value = edited.cast<int64_t>();

    int current_idx = 0;
    int i = 0;

    auto type = var.type();

    struct enum_value
    {
        std::string name;
        std::string pretty_name;
        int64_t value{};
    };

    std::vector<enum_value> names;
    for(auto kvp : type.data())
    {
        const auto& data = kvp.second;
        auto name = entt::get_name(data);
        auto pretty_name = entt::get_pretty_name(data);
        auto value = data.get(var);

        int64_t value64 = 0;
        if(value.allow_cast<int64_t>())
        {
            value64 = value.cast<int64_t>();
        }
        else
        {
            continue;
        }
        names.emplace_back(enum_value{name, pretty_name, value64});

        if(value64 == current_value)
        {
            current_idx = i;
        }
        ++i;
    }

    if(current_idx >= static_cast<int>(names.size()))
    {
        return {};
    }

    inspect_result result{};

    if(info.read_only)
    {
        ImGui::LabelText("##enum", "%s", names[current_idx].pretty_name.c_str());
    }
    else
    {
        int listbox_item_size = static_cast<int>(names.size());

        ImGuiComboFlags flags = 0;

        if(ImGui::BeginCombo("##enum", names[current_idx].pretty_name.c_str(), flags))
        {
            for(int n = 0; n < listbox_item_size; n++)
            {
                const bool is_selected = (current_idx == n);

                if(ImGui::Selectable(names[n].pretty_name.c_str(), is_selected))
                {
                    current_idx = n;
                    result.changed = true;
                    result.edit_finished |= true;

                    edited = names[n].value;

                    if(edited.allow_cast(var.type()))
                    {
                        var = std::move(edited);
                    }
                }

                ImGui::DrawItemActivityOutline();

                if(is_selected)
                    ImGui::SetItemDefaultFocus();
            }

            ImGui::EndCombo();
        }
        ImGui::DrawItemActivityOutline();
    }

    return result;
}

auto inspect_var(rtti::context& ctx,
                 entt::meta_any& var,
                 const meta_any_proxy& var_proxy,
                 const var_info& info,
                 const entt::meta_custom& custom) -> inspect_result
{

    entt::as_derived(var);
    auto type = var.type();

    meta_any_proxy derived_var_proxy;
    derived_var_proxy.impl->parent = var_proxy.impl;
    derived_var_proxy.impl->type_name = entt::get_pretty_name(var.type());
    derived_var_proxy.impl->name = var_proxy.impl->name;
    derived_var_proxy.impl->getter = [parent_proxy = var_proxy](entt::meta_any& result) -> bool
    {      
        if(parent_proxy.impl->getter(result) && result)
        {
            entt::as_derived(result);
            return true;
        }
        return false;
    };
    derived_var_proxy.impl->setter = [parent_proxy = var_proxy](meta_any_proxy& proxy, const entt::meta_any& value, uint64_t execution_count) mutable
    {
        entt::meta_any var;
        if(proxy.impl->getter(var) && var)
        {
            var.assign(value);
            return parent_proxy.impl->setter(parent_proxy, var, execution_count);
        }
        return false;
    };

    entt::meta_any old_var;
    if(info.is_copyable)
    {
        old_var = var;
    }

    inspect_result result{};

    // A value drawn inside a read-only scope (an asset the project does not own, a shared setting) is read only for
    // its inspector too, whoever calls for it.
    var_info shown_info = info;
    shown_info.read_only = info.read_only || ImGui::IsReadonly();
    ImGui::PushReadonly(shown_info.read_only);

    // ImGui::PushStyleColor(ImGuiCol_Separator, ImGui::GetStyleColorVec4(ImGuiCol_Text));
    auto inspector = get_inspector(ctx, type);
    if(inspector)
    {
        result |= inspector->inspect(ctx, var, derived_var_proxy, shown_info, custom);
    }
    else if(type.is_enum())
    {
        result |= inspect_enum(ctx, var, derived_var_proxy, shown_info);
    }
    else
    {
        result |= inspect_var_properties(ctx, var, derived_var_proxy, shown_info, custom);
    }

    // Record override if this was a property change in a prefab instance
    if(info.is_property)
    {
        if(result.changed)
        {
            auto& override_ctx = ctx.get_cached<prefab_override_context>();
            add_property_action(ctx, override_ctx, result, derived_var_proxy, old_var, var, custom);
        }

        focus_row_on_undo_redo(ctx, derived_var_proxy.impl->name);
    }

    ImGui::PopReadonly();
    // ImGui::PopStyleColor();
    return result;
}

auto inspect_var_properties_impl(rtti::context& ctx,
                                 entt::meta_any& var,
                                 const meta_any_proxy& var_proxy,
                                 const entt::meta_type& type,
                                 const var_info& info,
                                 const entt::meta_custom& custom,
                                 const property_drawer& drawer) -> inspect_result
{
    auto properties = type.data();

    inspect_result result{};
    const auto draw = [&](const entt::meta_data& prop)
    {
        if(!drawer || !drawer(var, prop, result))
        {
            result |= inspect_property(ctx, var, var_proxy, prop);
        }
    };
    if(properties.begin() == properties.end())
    {
        if(type.is_enum())
        {
            result |= inspect_enum(ctx, var, var_proxy, info);
        }

        if(type.is_sequence_container())
        {
            auto name = entt::get_pretty_name(custom);
            auto tooltip = entt::get_attribute_as<std::string>(custom, "tooltip");
            result |= inspect_array(ctx, var, var_proxy, name, tooltip, info, custom);
        }

        if(type.is_associative_container())
        {
            auto name = entt::get_pretty_name(custom);
            auto tooltip = entt::get_attribute_as<std::string>(custom, "tooltip");
            result |= inspect_associative_container(ctx, var, var_proxy, name, tooltip, info, custom);
        }
    }
    else
    {
        std::vector<std::pair<std::string, std::vector<entt::meta_data>>> grouped_props;
        for(auto kvp : properties)
        {
            const auto& prop = kvp.second;
            if(!entt::is_property_visible(var, prop) || is_drawn_by_sibling(type, prop))
            {
                continue;
            }
            // figure out the group name ("" if none)
            auto group = entt::get_attribute_as<std::string>(prop, "group");

            // try to find an existing entry for this group
            auto it = std::find_if(grouped_props.begin(),
                                   grouped_props.end(),
                                   [&](auto& kv)
                                   {
                                       return kv.first == group;
                                   });

            if(it == grouped_props.end())
            {
                // first time we see this group: append a new pair
                grouped_props.emplace_back(group, std::vector<entt::meta_data>{prop});
            }
            else
            {
                // already have this group: just push into its vector
                it->second.emplace_back(prop);
            }
        }
        size_t i = 0;
        for(auto& kvp : grouped_props)
        {
            auto& props = kvp.second;

            const auto& group_name = kvp.first;

            if(group_name.empty())
            {
                for(auto&& prop : props)
                {
                    ImGui::PushID(i);
                    draw(prop);
                    ImGui::PopID();
                    i++;
                }
            }
            else
            {
                // The inspector's filter: a group without a match is not drawn; one whose name matched is drawn whole.
                const filter_match group_match = match_group_filter(ctx, var, group_name, props);
                if(!group_match.is_shown)
                {
                    // The properties after the group keep their ids while the filter hides it.
                    i += props.size();
                    continue;
                }
                const inspector_filter_whole_scope whole_group(ctx, group_match.is_whole);
                // A group is a section titled with its name, as a sub-object is. "group_foldable" on one of its
                // properties makes it a foldout, folded at first with "group_collapsed".
                if(!has_group_attribute(props, "group_foldable"))
                {
                    draw_header_row(ctx, group_name);
                    ImGui::PushID(group_name.c_str());
                    for(auto& prop : props)
                    {
                        ImGui::PushID(i);
                        draw(prop);
                        ImGui::PopID();
                        i++;
                    }
                    ImGui::PopID();
                    continue;
                }
                property_layout_group group(group_name);
                ImGui::SetNextItemOpen(!has_group_attribute(props, "group_collapsed"), ImGuiCond_Appearing);
                open_next_node_while_filtering();
                ImGui::BeginGroup();
                const float header_x = ImGui::GetCursorScreenPos().x;
                ImGui::AlignTextToFramePadding();
                ImGui::PushFont(ImGui::Font::SemiBold);
                bool open = ImGui::TreeNodeEx(group_name.c_str(), ImGuiTreeNodeFlags_SpanAvailWidth);
                // bool open = ImGui::CollapsingSection(group_name.c_str());
                ImGui::PopFont();
                if(open)
                {
                    ImGui::TreePush(group_name.c_str());
                    ImGui::PushID(group_name.c_str());
                    {
                        const container_widgets::body_frame body(header_x);
                        const property_rows_scope rows(ctx);
                        for(auto& prop : props)
                        {
                            ImGui::PushID(i);
                            draw(prop);
                            ImGui::PopID();
                            i++;
                        }
                    }
                    ImGui::PopID();
                    ImGui::TreePop();

                    ImGui::TreePop();
                }
                else
                {
                    // The properties after the group keep their ids while it is folded.
                    i += props.size();
                }

                ImGui::EndGroup();

            }
        }
    }

    return result;
}

auto inspect_var_properties(rtti::context& ctx,
                            entt::meta_any& var,
                            const meta_any_proxy& var_proxy,
                            const var_info& info,
                            const entt::meta_custom& custom) -> inspect_result
{
    return inspect_var_properties(ctx, var, var_proxy, info, custom, {});
}

auto inspect_var_properties(rtti::context& ctx,
                            entt::meta_any& var,
                            const meta_any_proxy& var_proxy,
                            const var_info& info,
                            const entt::meta_custom& custom,
                            const property_drawer& drawer) -> inspect_result
{
    inspect_result result{};
    const property_rows_scope rows(ctx);
    for(auto base : var.type().base())
    {
        result |= inspect_var_properties_impl(ctx, var, var_proxy, base.second, info, custom, drawer);
    }

    entt::as_derived(var);
    result |= inspect_var_properties_impl(ctx, var, var_proxy, var.type(), info, custom, drawer);

    return result;
}

} // namespace unravel
