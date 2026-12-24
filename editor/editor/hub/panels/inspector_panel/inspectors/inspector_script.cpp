#include "inspector_script.h"
#include "inspector_script_members.h"
#include "editor/imgui/integration/imgui.h"
#include <editor/editing/script_commands.h>
#include <editor/scripting/custom_editors.h>
#include <editor/scripting/editor_script_system.h>
#include <editor/imgui/integration/imgui_context_menu_style.h>
#include <editor/imgui/integration/imgui_style.h>
#include "entt/core/any.hpp"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"
#include "inspectors.h"
#include "inspector_container_widgets.h"
#include <engine/assets/asset_manager.h>
#include <dotnetpp/dotnetpp.h>
#include <engine/scripting/ecs/systems/script_interop.h>
#include <engine/scripting/ecs/systems/script_system.h>
#include <engine/scripting/script_asset_reference.h>
#include <engine/scripting/script_gradient.h>
#include <hpp/optional.hpp>

#include <algorithm>
#include <functional>
#include <map>
#include <unordered_map>
#include <type_traits>
#include <utility>

#include <core/string_utils/utils.h>

#include <graphics/texture.h>

#include <engine/layers/layer_mask.h>
#include <engine/rendering/font.h>
#include <engine/rendering/material.h>
#include <engine/rendering/mesh.h>


#include <engine/animation/animation.h>
#include <engine/animation/animation_controller.h>
#include <engine/audio/audio_clip.h>
#include <engine/video/video_clip.h>
#include <engine/ecs/prefab.h>
#include <engine/physics/destruction/destructible.h>
#include <engine/physics/physics_material.h>
#include <stack>

namespace unravel
{

auto get_mono_type_stack() -> std::stack<dotnet::type>&
{
    static std::stack<dotnet::type> stack;
    return stack;
}

void push_mono_type(const dotnet::type& type)
{
    get_mono_type_stack().push(type);
}

void pop_mono_type()
{
    get_mono_type_stack().pop();
}

auto get_current_mono_type() -> dotnet::type
{
    if(get_mono_type_stack().empty())
    {
        return {};
    }
    return get_mono_type_stack().top();
}

auto get_script_command_targets() -> std::vector<entt::handle>&
{
    static std::vector<entt::handle> targets;
    return targets;
}

namespace
{
/// The script objects whose members are being drawn, the innermost last, by their pinned object: the key their
/// inspector's row_notes take.
auto get_drawn_mono_objects() -> std::vector<const void*>&
{
    static std::vector<const void*> objects;
    return objects;
}

/// Makes @p object the innermost object whose members are drawn while it lives.
struct drawn_mono_object_scope
{
    explicit drawn_mono_object_scope(const void* object)
    {
        get_drawn_mono_objects().push_back(object);
    }
    ~drawn_mono_object_scope()
    {
        get_drawn_mono_objects().pop_back();
    }
    drawn_mono_object_scope(const drawn_mono_object_scope&) = delete;
    auto operator=(const drawn_mono_object_scope&) -> drawn_mono_object_scope& = delete;
};

/// The member of the innermost drawn object whose row is being drawn: how its attributes present it, and what its
/// row's label menu lists after the row's own items (its [ContextMenuItem] items).
struct drawn_script_member
{
    const void* object{};
    std::string name;
    const script_member_presentation* presentation{};
    std::function<void()> menu_items;
};

/// What a script_member_filter_scope asks of the object drawn next: the member at a path, or all but some members.
struct script_member_filter
{
    std::vector<std::string> path;
    std::string label;
    std::vector<std::string> excluded;

    auto is_active() const -> bool
    {
        return !path.empty() || !excluded.empty();
    }

    auto allows(const std::string& name) const -> bool
    {
        if(!path.empty())
        {
            return path.front() == name;
        }
        return std::find(excluded.begin(), excluded.end(), name) == excluded.end();
    }

    /// What the objects nested in the member @p name are drawn with: the rest of the path, or everything.
    auto get_nested() const -> script_member_filter
    {
        script_member_filter nested;
        if(path.size() > 1)
        {
            nested.path.assign(path.begin() + 1, path.end());
            nested.label = label;
        }
        return nested;
    }

    /// Whether the member drawn is one the path only passes through.
    auto passes_through() const -> bool
    {
        return path.size() > 1;
    }
};

auto get_script_member_filters() -> std::vector<script_member_filter>&
{
    static std::vector<script_member_filter> filters;
    return filters;
}

/// Makes @p filter the one the objects drawn next read, while it lives.
struct script_member_filter_push
{
    explicit script_member_filter_push(script_member_filter filter)
    {
        get_script_member_filters().push_back(std::move(filter));
    }
    ~script_member_filter_push()
    {
        get_script_member_filters().pop_back();
    }
    script_member_filter_push(const script_member_filter_push&) = delete;
    auto operator=(const script_member_filter_push&) -> script_member_filter_push& = delete;
};

/// The filter of the object drawn now; inactive when none is set.
auto get_current_script_member_filter() -> script_member_filter
{
    const auto& filters = get_script_member_filters();
    return filters.empty() ? script_member_filter{} : filters.back();
}

auto get_drawn_script_members() -> std::vector<drawn_script_member>&
{
    static std::vector<drawn_script_member> members;
    return members;
}

/// Makes @p member the member whose row is drawn while it lives.
struct drawn_script_member_scope
{
    explicit drawn_script_member_scope(drawn_script_member member)
    {
        get_drawn_script_members().push_back(std::move(member));
    }
    ~drawn_script_member_scope()
    {
        get_drawn_script_members().pop_back();
    }
    drawn_script_member_scope(const drawn_script_member_scope&) = delete;
    auto operator=(const drawn_script_member_scope&) -> drawn_script_member_scope& = delete;
};

/// The member being drawn when the row of @p name is its row: a row of the innermost drawn object, not an element of
/// its list or a row of an object nested in it. Null for any other row.
auto find_drawn_script_member(const std::string& name) -> const drawn_script_member*
{
    const auto& members = get_drawn_script_members();
    const auto& objects = get_drawn_mono_objects();
    if(members.empty() || objects.empty() || members.back().object != objects.back() || members.back().name != name)
    {
        return nullptr;
    }
    return &members.back();
}

/// How the attributes of the member @p name present it while its row is drawn; the defaults for any other row.
auto get_member_presentation(const std::string& name) -> const script_member_presentation&
{
    static const script_member_presentation defaults;
    const auto* member = find_drawn_script_member(name);
    return member != nullptr && member->presentation != nullptr ? *member->presentation : defaults;
}

/// The attributes a member's presentation hands to the inspector of its value: a number's limits, a text area's
/// lines, a color's channels.
auto make_presentation_attributes(const script_member_presentation& presentation) -> entt::attributes
{
    entt::attributes attributes;
    if(presentation.min)
    {
        attributes["min"] = *presentation.min;
    }
    if(presentation.max)
    {
        attributes["max"] = *presentation.max;
    }
    if(presentation.step)
    {
        attributes["step"] = *presentation.step;
    }
    if(presentation.text_area_min_lines > 0)
    {
        attributes["multiline"] = true;
        attributes["wrap"] = true;
        attributes["min_lines"] = presentation.text_area_min_lines;
        attributes["max_lines"] = presentation.text_area_max_lines;
    }
    if(!presentation.shows_alpha)
    {
        attributes["opaque"] = true;
    }
    if(presentation.is_hdr)
    {
        attributes["hdr"] = true;
    }
    return attributes;
}

/// Lays out the row of the member @p name of the object being drawn: its label, tooltip and label menu items as its
/// attributes give them, and under its value the notes its object's inspector gives the member (the warnings of a
/// script's OnValidate).
void push_member_row(property_layout& layout, const std::string& name)
{
    const auto& presentation = get_member_presentation(name);
    layout.set_data(presentation.get_label(name), presentation.tooltip);
    layout.set_notes_row(get_drawn_mono_objects().empty() ? nullptr : get_drawn_mono_objects().back(), name);
    if(const auto* member = find_drawn_script_member(name); member != nullptr && member->menu_items)
    {
        layout.set_menu_items(member->menu_items);
    }
    layout.push_layout();
}

/// The value a [Delayed] row shows while its edit is under way: one row is edited at a time.
struct delayed_member_edit
{
    ImGuiID row{};
    int frame{};
    entt::meta_any value;
};

auto get_delayed_member_edit() -> delayed_member_edit&
{
    static delayed_member_edit edit;
    return edit;
}

/**
 * @brief Draws the row of the member @p name, its value read and written through @p proxy, with what the member's
 * attributes ask for. A [Delayed] member shows its edit while it is under way and writes it, as one step, when it ends.
 */
auto inspect_member_value(rtti::context& ctx,
                          entt::meta_any& var,
                          meta_any_proxy& proxy,
                          const var_info& info,
                          const std::string& name) -> inspect_result
{
    const auto& presentation = get_member_presentation(name);
    auto attributes = make_presentation_attributes(presentation);
    attributes["pretty_name"] = presentation.get_label(name);
    const auto custom = entt::make_custom<entt::attributes>(attributes);
    property_layout layout;
    push_member_row(layout, name);
    if(!presentation.is_delayed || info.read_only || ImGui::IsReadonly())
    {
        return inspect_var(ctx, var, proxy, info, custom);
    }

    // The edit is kept while the row is drawn each frame; a row that was not drawn last frame drops it.
    auto& pending = get_delayed_member_edit();
    const ImGuiID row = ImGui::GetID("##delayed_value");
    const int frame = ImGui::GetFrameCount();
    const bool is_pending = pending.row == row && pending.frame >= frame - 1 && pending.value;
    entt::meta_any shown = is_pending ? pending.value : var;
    var_info shown_info = info;
    shown_info.is_property = false;
    const inspect_result drawn = inspect_var(ctx, shown, proxy, shown_info, custom);
    if(drawn.changed)
    {
        pending = {row, frame, shown};
    }
    else if(is_pending)
    {
        pending.frame = frame;
    }

    inspect_result result{};
    if(pending.row != row || !pending.value)
    {
        return result;
    }
    if(drawn.edit_finished)
    {
        entt::meta_any edited = std::move(pending.value);
        pending = {};
        result.changed = true;
        result.edit_finished = true;
        auto& override_ctx = ctx.get_cached<prefab_override_context>();
        add_property_action(ctx, override_ctx, result, proxy, var, edited, custom);
    }
    else if(!ImGui::IsAnyItemActive())
    {
        // The edit ended without being finished (Escape): nothing is written.
        pending = {};
    }
    return result;
}

/// A read-only row saying the member @p name holds no object of type @p type.
auto inspect_null_member(rtti::context& ctx, const std::string& name, const dotnet::type& type) -> inspect_result
{
    var_info field_info;
    field_info.is_property = true;
    field_info.read_only = true;
    std::string null_text = "null (" + type.get_name() + ")";
    entt::meta_any null_var = entt::forward_as_meta(null_text);
    auto null_var_proxy = make_proxy(null_var);
    property_layout layout;
    push_member_row(layout, name);
    return inspect_var(ctx, null_var, null_var_proxy, field_info);
}

/// The [ContextMenuItem] items of the member @p name of the script type @p type, for its row's label menu: each runs
/// its method on the entities the Inspector edits. Empty when the member has none.
auto make_field_menu_items(rtti::context& ctx, const dotnet::type& type, const std::string& name)
    -> std::function<void()>
{
    auto commands = script_commands::find_field_menus(ctx, type, name);
    if(commands.empty())
    {
        return {};
    }
    return [&ctx, commands = std::move(commands), targets = get_script_command_targets()]()
    {
        const auto refusal = script_commands::get_refusal(ctx);
        for(const auto* cmd : commands)
        {
            ImGui::PushID(cmd->id.c_str());
            if(ImGui::MenuItemIcon(ICON_MDI_PLAY, cmd->label.c_str(), nullptr, refusal.empty()))
            {
                script_commands::queue_run(ctx, cmd->id, targets);
            }
            ImGui::SetItemTooltipEx("%s", script_commands::get_tooltip(*cmd, refusal).c_str());
            ImGui::PopID();
        }
    };
}

/// A field or property of a script object the Inspector draws.
struct listed_script_member
{
    dotnet::field* field{};
    dotnet::property* property{};
    std::string name;
    /// Whether the member is public; one that is not shows in the debug view only, read only.
    bool is_public{};
    const script_member_presentation* presentation{};
};

/**
 * @brief The members of a script object the Inspector draws, in the order it draws them: the fields, then the
 * properties, each in declaration order, then moved by [Order]. Static and [Hide] members are left out, and members
 * that are not public unless @p is_debug_view.
 */
auto list_script_members(std::vector<dotnet::field>& fields,
                         std::vector<dotnet::property>& properties,
                         const script_type_presentation& presentation,
                         bool is_debug_view) -> std::vector<listed_script_member>
{
    std::vector<listed_script_member> members;
    for(auto& field : fields)
    {
        const bool is_public = field.get_visibility() == dotnet::visibility::vis_public;
        const bool is_listed = is_debug_view ? !field.is_backing_field() : is_public;
        auto name = field.get_name();
        const auto& member_presentation = presentation.find(name);
        if(is_listed && !field.is_static() && !member_presentation.is_hidden)
        {
            members.push_back({&field, nullptr, std::move(name), is_public, &member_presentation});
        }
    }
    for(auto& property : properties)
    {
        const bool is_public = property.get_visibility() == dotnet::visibility::vis_public;
        auto name = property.get_name();
        const auto& member_presentation = presentation.find(name);
        if((is_public || is_debug_view) && !property.is_static() && !member_presentation.is_hidden)
        {
            members.push_back({nullptr, &property, std::move(name), is_public, &member_presentation});
        }
    }
    std::stable_sort(members.begin(),
                     members.end(),
                     [](const listed_script_member& lhs, const listed_script_member& rhs)
                     {
                         return lhs.presentation->order < rhs.presentation->order;
                     });
    return members;
}

/// The members of one script type the Inspector draws, with the fields and properties they point into.
struct script_member_listing
{
    std::vector<dotnet::field> fields;
    std::vector<dotnet::property> properties;
    std::vector<listed_script_member> members;
    /// Where each member sits in members, by name.
    std::unordered_map<std::string, size_t> index_by_name;
};

/// Listed members in a row, for a range-for.
struct listed_member_range
{
    const listed_script_member* first{};
    const listed_script_member* last{};

    auto begin() const -> const listed_script_member*
    {
        return first;
    }
    auto end() const -> const listed_script_member*
    {
        return last;
    }
};

/**
 * @brief The members of @p type the Inspector draws (list_script_members), listed on the first call after the script
 * libraries load and kept while they stay loaded: a custom editor draws its rows one PropertyField at a time, each a
 * walk of the members. Main thread.
 */
auto get_script_member_listing(rtti::context& ctx, const dotnet::type& type, bool is_debug_view)
    -> script_member_listing&
{
    struct listing_cache
    {
        uint64_t libraries_version{};
        std::map<std::pair<const void*, bool>, script_member_listing> types;
    };
    static listing_cache cache;
    const auto version = ctx.get_cached<script_system>().get_libraries_version();
    if(cache.libraries_version != version)
    {
        cache = {};
        cache.libraries_version = version;
    }
    const auto key = std::make_pair(static_cast<const void*>(type.get_internal_ptr()), is_debug_view);
    const auto found = cache.types.find(key);
    if(found != cache.types.end())
    {
        return found->second;
    }
    auto& listing = cache.types[key];
    listing.fields = type.get_fields(true);
    listing.properties = type.get_properties(true);
    listing.members =
        list_script_members(listing.fields, listing.properties, get_script_type_presentation(ctx, type), is_debug_view);
    for(size_t i = 0; i < listing.members.size(); ++i)
    {
        listing.index_by_name.emplace(listing.members[i].name, i);
    }
    return listing;
}

/// The members of @p listing that @p filter lets draw: the one its path starts at, or all.
auto get_members_to_draw(const script_member_listing& listing, const script_member_filter& filter) -> listed_member_range
{
    const auto* members = listing.members.data();
    if(filter.path.empty())
    {
        return {members, members + listing.members.size()};
    }
    const auto found = listing.index_by_name.find(filter.path.front());
    if(found == listing.index_by_name.end())
    {
        return {};
    }
    return {members + found->second, members + found->second + 1};
}

/// What a member's attributes draw above its row: its [Space] gap, then its [Header] titles.
void draw_member_decorations(const script_member_presentation& presentation, bool has_rows_above)
{
    if(presentation.space > 0.0f)
    {
        // [Space] is in pixels at a display scale of 100%, where the Inspector's text has the size its font was
        // loaded at.
        const float scale = ImGui::GetFontSize() / ImGui::GetFont()->LegacySize;
        ImGui::Dummy(ImVec2(0.0f, presentation.space * scale));
        has_rows_above = false;
    }
    for(const auto& header : presentation.headers)
    {
        draw_property_header(header, has_rows_above);
        has_rows_above = false;
    }
}

/// The [HelpBox] boxes of a member, under its row.
void draw_member_help_boxes(const script_member_presentation& presentation)
{
    using message_type = script_member_presentation::message_type;
    int index = 0;
    for(const auto& box : presentation.help_boxes)
    {
        const char* icon = nullptr;
        ImU32 color = imgui_style::get_muted_text_color_u32();
        switch(box.type)
        {
            case message_type::none:
                break;
            case message_type::info:
                icon = ICON_MDI_INFORMATION_OUTLINE;
                color = ImGui::ColorConvertFloat4ToU32(imgui_style::get_accent_color());
                break;
            case message_type::warning:
                icon = ICON_MDI_ALERT;
                color = imgui_style::get_warning_color_u32();
                break;
            case message_type::error:
                icon = ICON_MDI_ALERT_CIRCLE;
                color = imgui_style::get_error_color_u32();
                break;
        }
        const std::string id = "##help_box" + std::to_string(index++);
        draw_inspector_help_box(id.c_str(), icon, color, box.text);
    }
}

/// The first line of an exception's text: a managed exception's type and message, without its stack trace.
auto get_first_line(const std::string& text) -> std::string
{
    return text.substr(0, text.find('\n'));
}

/// Restores ImGui's stacks after an inspector unwound out of a script getter partway through its widgets. The
/// imbalance is expected there, so ImGui's error report (assert, log, tooltip) stays quiet for it.
void recover_imgui_state_after_getter(const ImGuiErrorRecoveryState& state)
{
    ImGuiIO& io = ImGui::GetIO();
    const bool was_asserting = io.ConfigErrorRecoveryEnableAssert;
    const bool was_logging = io.ConfigErrorRecoveryEnableDebugLog;
    const bool was_showing_tooltip = io.ConfigErrorRecoveryEnableTooltip;
    io.ConfigErrorRecoveryEnableAssert = false;
    io.ConfigErrorRecoveryEnableDebugLog = false;
    io.ConfigErrorRecoveryEnableTooltip = false;
    ImGui::ErrorRecoveryTryToRecoverState(&state);
    io.ConfigErrorRecoveryEnableAssert = was_asserting;
    io.ConfigErrorRecoveryEnableDebugLog = was_logging;
    io.ConfigErrorRecoveryEnableTooltip = was_showing_tooltip;
}

/// A read-only row naming the exception a property's getter threw; its tooltip holds the full text.
auto inspect_getter_exception(rtti::context& ctx, const std::string& name, const std::exception& e) -> inspect_result
{
    var_info field_info;
    field_info.is_property = true;
    field_info.read_only = true;
    std::string text = "Getter threw " + get_first_line(e.what());
    entt::meta_any var = entt::forward_as_meta(text);
    auto var_proxy = make_proxy(var);
    property_layout layout;
    push_member_row(layout, name);
    const inspect_result result = inspect_var(ctx, var, var_proxy, field_info);
    ImGui::SetItemTooltipEx("%s", e.what());
    return result;
}

/**
 * @brief Runs @p inspect, which reads a script property through its getter. The getter is the script's own code and
 * may throw - one that reads state only play mode sets up, say. The throw shows as a read-only row naming the
 * exception rather than unwinding out of the inspector and the frame.
 */
template<typename Inspect>
auto inspect_property_guarded(rtti::context& ctx, const std::string& name, Inspect&& inspect) -> inspect_result
{
    ImGuiErrorRecoveryState imgui_state;
    ImGui::ErrorRecoveryStoreState(&imgui_state);
    const size_t type_depth = get_mono_type_stack().size();
    try
    {
        return inspect();
    }
    catch(const std::exception& e)
    {
        recover_imgui_state_after_getter(imgui_state);
        while(get_mono_type_stack().size() > type_depth)
        {
            pop_mono_type();
        }
        return inspect_getter_exception(ctx, name, e);
    }
}

/// How many row segments lead to each script object drawn now, the innermost last: the segments after them name a
/// value of that script.
auto get_script_root_depths() -> std::vector<size_t>&
{
    static std::vector<size_t> depths;
    return depths;
}

/// Makes the script object drawn from @p depth row segments the innermost one while it lives.
struct script_root_scope
{
    explicit script_root_scope(size_t depth)
    {
        get_script_root_depths().push_back(depth);
    }
    ~script_root_scope()
    {
        get_script_root_depths().pop_back();
    }
    script_root_scope(const script_root_scope&) = delete;
    auto operator=(const script_root_scope&) -> script_root_scope& = delete;
};

/// The depths of the drawn objects whose list member a drawer draws the elements of, the innermost last: an object
/// drawn while the drawn objects are that many is one of the elements.
auto get_script_element_drawer_depths() -> std::vector<size_t>&
{
    static std::vector<size_t> depths;
    return depths;
}

/// Makes the elements of the list member drawn now ones a drawer draws, while it lives.
struct script_element_drawer_scope
{
    script_element_drawer_scope()
    {
        get_script_element_drawer_depths().push_back(get_drawn_mono_objects().size());
    }
    ~script_element_drawer_scope()
    {
        get_script_element_drawer_depths().pop_back();
    }
    script_element_drawer_scope(const script_element_drawer_scope&) = delete;
    auto operator=(const script_element_drawer_scope&) -> script_element_drawer_scope& = delete;
};

/// The path of the value whose row is drawn now from the innermost script down, as SerializedProperty names it
/// ("stats.range", "waves[2]"); empty outside a script.
auto get_drawn_script_value_path(const prefab_override_context& override_ctx) -> std::string
{
    const auto& roots = get_script_root_depths();
    const auto& segments = override_ctx.row_segments;
    if(roots.empty() || roots.back() >= segments.size())
    {
        return {};
    }
    std::string path;
    for(size_t i = roots.back(); i < segments.size(); ++i)
    {
        const auto& segment = segments[i];
        if(!path.empty() && !segment.empty() && segment.front() != '[')
        {
            path += '.';
        }
        path += segment;
    }
    return path;
}

/// Draws the row of the member @p name, whose row segment is pushed, with its C# drawer: nothing when its default row
/// must draw instead.
auto draw_script_member_with_drawer(rtti::context& ctx,
                                    const script_member_presentation& presentation,
                                    const std::string& name) -> hpp::optional<inspect_result>
{
    const auto path = get_drawn_script_value_path(ctx.get_cached<prefab_override_context>());
    if(path.empty())
    {
        return {};
    }
    custom_drawer_row row;
    row.label = presentation.get_label(name);
    row.tooltip = presentation.tooltip;
    row.notes_object = get_drawn_mono_objects().empty() ? nullptr : get_drawn_mono_objects().back();
    row.notes_property = name;
    if(const auto* member = find_drawn_script_member(name); member != nullptr)
    {
        row.menu_items = member->menu_items;
    }
    return ctx.get_cached<editor_script_system>().get_custom_editors().draw_property(ctx, path, row);
}

/// The object whose members the Inspector draws whatever its type (script_member_owner_scope); null when none.
auto get_script_member_owner() -> const void*&
{
    static const void* owner = nullptr;
    return owner;
}

/// Draws the object about to be drawn with the C# drawer of its list's elements, when it is such an element: nothing
/// when it is not one, or its default row must draw.
auto draw_script_element_with_drawer(rtti::context& ctx) -> hpp::optional<inspect_result>
{
    const auto& depths = get_script_element_drawer_depths();
    const auto& override_ctx = ctx.get_cached<prefab_override_context>();
    const auto& segments = override_ctx.row_segments;
    if(depths.empty() || depths.back() != get_drawn_mono_objects().size() || segments.empty() ||
       segments.back().empty() || segments.back().front() != '[')
    {
        return {};
    }
    const auto path = get_drawn_script_value_path(override_ctx);
    if(path.empty())
    {
        return {};
    }
    // The element's row shows its label: the drawer draws beside it.
    return ctx.get_cached<editor_script_system>().get_custom_editors().draw_property(ctx, path, {});
}
} // namespace

script_member_filter_scope::script_member_filter_scope(std::vector<std::string> path,
                                                       std::string label,
                                                       std::vector<std::string> excluded)
{
    get_script_member_filters().push_back({std::move(path), std::move(label), std::move(excluded)});
}

script_member_filter_scope::~script_member_filter_scope()
{
    get_script_member_filters().pop_back();
}

script_member_owner_scope::script_member_owner_scope(const dotnet::object_pinned_ptr& object)
    : previous_(std::exchange(get_script_member_owner(), object.get()))
{
}

script_member_owner_scope::~script_member_owner_scope()
{
    get_script_member_owner() = previous_;
}

/**
 * @brief Creates a proxy for a nested serializable object field
 * 
 * This creates a proxy that can access nested object fields while maintaining
 * proper property paths for the undo/redo system.
 */
template<typename Invoker>
auto make_nested_object_proxy(const meta_any_proxy& obj_proxy, const Invoker& mutable_field) -> meta_any_proxy
{
    meta_any_proxy nested_proxy;
    nested_proxy.impl->parent = obj_proxy.impl;
    auto field_name = mutable_field.get_name();
    nested_proxy.impl->type_name = mutable_field.get_type().get_fullname();
    nested_proxy.impl->name = [&]()
    {
        const auto& parent_name = obj_proxy.impl->name;
        if(parent_name.empty())
        {
            return field_name;
        }
        return fmt::format("{}/{}", parent_name, field_name);
    }();
    
    nested_proxy.impl->getter = [obj_proxy, field_name](entt::meta_any& result) mutable
    {
        entt::meta_any obj_var;
        if(obj_proxy.impl->getter(obj_var) && obj_var)
        {
            auto pinned_ptr = obj_var.cast<dotnet::object_pinned_ptr>();
            if(!pinned_ptr)
            {
                return false;
            }
            const auto& mono_obj = pinned_ptr->get_object();
            
            // Recreate the invoker from the field name
            auto obj_type = mono_obj.get_type();
            auto field = obj_type.get_field(field_name);
            auto invoker = dotnet::make_field_invoker<dotnet::object>(field);
            
            auto nested_obj = invoker.get_value(mono_obj);
            if(nested_obj.valid())
            {
                // Create a pinned pointer to avoid dangling references
                auto nested_pinned = dotnet::make_object_pinned(nested_obj);
                result = entt::meta_any{std::in_place_type<dotnet::object_pinned_ptr>, nested_pinned};
                return true;
            }
        }
        return false;
    };
    
    nested_proxy.impl->setter = [parent_proxy = obj_proxy, field_name](meta_any_proxy& proxy, const entt::meta_any& value, uint64_t execution_count) mutable
    {
        entt::meta_any obj_var;
        if(parent_proxy.impl->getter(obj_var) && obj_var)
        {
            auto pinned_ptr = obj_var.cast<dotnet::object_pinned_ptr>();
            if(!pinned_ptr)
            {
                return false;
            }
            if(auto nested_pinned_ptr = value.try_cast<dotnet::object_pinned_ptr>())
            {
                // Recreate the invoker from the field name
                auto mono_obj = pinned_ptr->get_object();
                auto obj_type = mono_obj.get_type();
                auto field = obj_type.get_field(field_name);
                auto invoker = dotnet::make_field_invoker<dotnet::object>(field);
                
                auto nested_obj = (*nested_pinned_ptr)->get_object();
                invoker.set_value(mono_obj, nested_obj);
                return parent_proxy.impl->setter(parent_proxy, obj_var, execution_count);
            }
        }
        return false;
    };
    
    return nested_proxy;
}

/**
 * @brief Creates a proxy for a nested serializable object property
 * 
 * This creates a proxy that can access nested object properties while maintaining
 * proper property paths for the undo/redo system.
 */
template<typename Invoker>
auto make_nested_property_proxy(const meta_any_proxy& obj_proxy, const Invoker& mutable_property) -> meta_any_proxy
{
    meta_any_proxy nested_proxy;
    nested_proxy.impl->parent = obj_proxy.impl;
    auto prop_name = mutable_property.get_name();
    nested_proxy.impl->type_name = mutable_property.get_type().get_fullname();
    nested_proxy.impl->name = [&]()
    {
        const auto& parent_name = obj_proxy.impl->name;
        if(parent_name.empty())
        {
            return prop_name;
        }
        return fmt::format("{}/{}", parent_name, prop_name);
    }();

    nested_proxy.impl->getter = [obj_proxy, prop_name](entt::meta_any& result) mutable
    {
        entt::meta_any obj_var;
        if(obj_proxy.impl->getter(obj_var) && obj_var)
        {
            auto pinned_ptr = obj_var.cast<dotnet::object_pinned_ptr>();
            if(!pinned_ptr)
            {
                return false;
            }
            const auto& mono_obj = pinned_ptr->get_object();
            
            // Recreate the invoker from the property name
            auto obj_type = mono_obj.get_type();
            auto property = obj_type.get_property(prop_name);
            auto invoker = dotnet::make_property_invoker<dotnet::object>(property);
            
            auto nested_obj = invoker.get_value(mono_obj);
            if(nested_obj.valid())
            {
                // Create a pinned pointer to avoid dangling references
                auto nested_pinned = dotnet::make_object_pinned(nested_obj);
                result = entt::meta_any{std::in_place_type<dotnet::object_pinned_ptr>, nested_pinned};
                return true;
            }
        }
        return false;
    };
    
    nested_proxy.impl->setter = [parent_proxy = obj_proxy, prop_name](meta_any_proxy& proxy, const entt::meta_any& value, uint64_t execution_count) mutable
    {
        entt::meta_any obj_var;
        if(parent_proxy.impl->getter(obj_var) && obj_var)
        {
            auto pinned_ptr = obj_var.cast<dotnet::object_pinned_ptr>();
            if(!pinned_ptr)
            {
                return false;
            }
            if(auto nested_pinned_ptr = value.try_cast<dotnet::object_pinned_ptr>())
            {
                // Recreate the invoker from the property name
                auto mono_obj = pinned_ptr->get_object();
                auto obj_type = mono_obj.get_type();
                auto property = obj_type.get_property(prop_name);
                auto invoker = dotnet::make_property_invoker<dotnet::object>(property);
                
                const auto& nested_obj = (*nested_pinned_ptr)->get_object();
                invoker.set_value(mono_obj, nested_obj);
                return parent_proxy.impl->setter(parent_proxy, obj_var, execution_count);
            }
        }
        return false;
    };
    
    return nested_proxy;
}

/// How a nested serializable object is presented: a section titled with the member's name, as C++ sub-objects are,
/// or a foldout when the member has [Foldable].
struct nested_object_layout
{
    /// The member's name: what the section is known by.
    std::string name;
    /// The section's title or the foldout's label: [Label]'s text, or the member's name.
    std::string label;
    /// [Foldable]: a foldout instead of a titled section.
    bool is_foldable{};
    /// [Header] titles the member already, so the section draws no title of its own.
    bool has_header{};
    /// Members are drawn above this one, so its title follows a blank line.
    bool has_rows_above{};
};

// Forward declaration for recursive serializable object inspection
auto inspect_serializable_object(rtti::context& ctx,
                                 dotnet::object_pinned_ptr pinned_ptr,
                                 const meta_any_proxy& obj_proxy,
                                 const nested_object_layout& layout,
                                 const var_info& info) -> inspect_result;

/**
 * @brief Proxy wrapper for mono field access that integrates with meta_any_proxy system
 * 
 * This allows script field changes to be properly recorded in the undo/redo system
 * by providing a bridge between mono field access and the engine's property system.
 */
template<typename T>
struct mono_field_proxy
{
    dotnet::field field;
    std::string field_name;
    
    mono_field_proxy(dotnet::field f) : field(f), field_name(f.get_name()) {}
    
    auto get_name() const -> std::string { return field_name; }
    
    auto get_value(dotnet::object& obj) const -> T
    {
        auto invoker = dotnet::make_field_invoker<T>(field);
        return invoker.get_value(obj);
    }
    
    void set_value(dotnet::object& obj, const T& value) const
    {
        auto invoker = dotnet::make_field_invoker<T>(field);
        invoker.set_value(obj, value);
    }
    
    auto get_attributes() const
    {
        return field.get_attributes();
    }
    
    auto get_type() const
    {
        return field.get_type();
    }
    
    auto is_readonly() const { return field.is_readonly(); }
    auto is_const() const { return field.is_const(); }
};

/**
 * @brief Proxy wrapper for mono property access that integrates with meta_any_proxy system
 * 
 * This allows script property changes to be properly recorded in the undo/redo system
 * by providing a bridge between mono property access and the engine's property system.
 */
template<typename T>
struct mono_property_proxy
{
    dotnet::property property;
    std::string property_name;
    
    mono_property_proxy(dotnet::property p) : property(p), property_name(p.get_name()) {}
    
    auto get_name() const -> std::string { return property_name; }
    
    auto get_value(dotnet::object& obj) const -> T
    {
        auto invoker = dotnet::make_property_invoker<T>(property);
        return invoker.get_value(obj);
    }
    
    void set_value(dotnet::object& obj, const T& value) const
    {
        auto invoker = dotnet::make_property_invoker<T>(property);
        invoker.set_value(obj, value);
    }
    
    auto get_attributes() const
    {
        return property.get_attributes();
    }
    
    auto get_type() const
    {
        return property.get_type();
    }
    
    auto is_readonly() const { return property.is_readonly(); }
};

/**
 * @brief Creates a meta_any_proxy that can access script fields through the proxy wrapper
 * 
 * This creates the bridge between script field access and the engine's undo/redo system.
 * The proxy stores lambdas that know how to navigate from the parent object to the specific field.
 */
template<typename T, typename ProxyType>
auto make_script_proxy(const meta_any_proxy& obj_proxy, const ProxyType& script_proxy) -> meta_any_proxy
{
    meta_any_proxy field_proxy;
    field_proxy.impl->parent = obj_proxy.impl;
    field_proxy.impl->type_name = script_proxy.get_type().get_fullname();

    field_proxy.impl->name = [&]()
    {
        const auto& parent_name = obj_proxy.impl->name;
        if(parent_name.empty())
        {
            return script_proxy.get_name();
        }
        return fmt::format("{}/{}", parent_name, script_proxy.get_name());
    }();

    field_proxy.impl->getter = [obj_proxy, script_proxy](entt::meta_any& result) mutable
    {
        entt::meta_any obj_var;
        if(obj_proxy.impl->getter(obj_var) && obj_var)
        {
            auto pinned_ptr = obj_var.cast<dotnet::object_pinned_ptr>();
            if(!pinned_ptr)
            {
                return false;
            }
            const auto& mono_obj_const = pinned_ptr->get_object();
            if(!mono_obj_const.valid())
            {
                return false;
            }
            // get_value requires non-const reference, but it only reads
            auto& mono_obj = const_cast<dotnet::object&>(mono_obj_const);
            auto field_value = script_proxy.get_value(mono_obj);
            // Create an owned copy to avoid dangling references
            result = entt::meta_any{std::in_place_type<T>, field_value};
            return true;
        }
        return false;
    };
    
    field_proxy.impl->setter = [parent_proxy = obj_proxy, script_proxy](meta_any_proxy& proxy, const entt::meta_any& value, uint64_t execution_count) mutable
    {
        entt::meta_any obj_var;
        if(parent_proxy.impl->getter(obj_var) && obj_var)
        {
            auto pinned_ptr = obj_var.cast<dotnet::object_pinned_ptr>();
            if(!pinned_ptr)
            {
                return false;
            }
            if(value.try_cast<T>())
            {
                auto mono_obj = pinned_ptr->get_object();
                script_proxy.set_value(mono_obj, value.cast<T>());
                return parent_proxy.impl->setter(parent_proxy, obj_var, execution_count);
            }
        }
        return false;
    };
    
    return field_proxy;
}

/**
 * @brief Creates a specialized proxy for entity handle fields/properties in script objects
 * 
 * This handles the conversion between mono entity fields/properties and engine entity handles,
 * avoiding capturing heavy invoker objects by storing only the field/property name.
 */
template<typename Invoker>
auto make_entity_handle_proxy(const meta_any_proxy& obj_proxy, const Invoker& mutable_field, rtti::context& ctx) -> meta_any_proxy
{
    meta_any_proxy handle_proxy;
    handle_proxy.impl->parent = obj_proxy.impl;
    auto field_name = mutable_field.get_name();
    constexpr bool is_property = std::is_base_of<dotnet::property, Invoker>::value;
    
    handle_proxy.impl->type_name = mutable_field.get_type().get_fullname();
    handle_proxy.impl->name = [&]()
    {
        const auto& parent_name = obj_proxy.impl->name;
        if(parent_name.empty())
        {
            return field_name;
        }
        return fmt::format("{}/{}", parent_name, field_name);
    }();
    
    // The registry is the field's own: an undo reads the field while no inspector draws. The script's object is
    // looked up first, so the registry is asked only while the script's entity is in it.
    auto* const registry = ctx.get_cached<inspector_context>().inspected_registry;
    handle_proxy.impl->getter = [obj_proxy, field_name, registry](entt::meta_any& result) mutable
    {
        entt::meta_any obj_var;
        if(obj_proxy.impl->getter(obj_var) && obj_var)
        {
            auto pinned_ptr = obj_var.cast<dotnet::object_pinned_ptr>();
            if(!pinned_ptr)
            {
                return false;
            }
            const auto& mono_obj = pinned_ptr->get_object();
            
            // Recreate the invoker from the field/property name
            auto obj_type = mono_obj.get_type();
            entt::entity entity{};
            if constexpr(is_property)
            {
                auto property = obj_type.get_property(field_name);
                auto invoker = dotnet::make_property_invoker<entt::entity>(property);
                entity = invoker.get_value(mono_obj);
            }
            else
            {
                auto field = obj_type.get_field(field_name);
                auto invoker = dotnet::make_field_invoker<entt::entity>(field);
                entity = invoker.get_value(mono_obj);
            }
            
            if(registry == nullptr)
            {
                return false;
            }
            const auto handle = from_script_entity(*registry, entity);
            // Create an owned copy to avoid dangling references
            result = entt::meta_any{std::in_place_type<entt::handle>, handle};
            return true;
        }
        return false;
    };
    
    handle_proxy.impl->setter = [parent_proxy = obj_proxy, field_name](meta_any_proxy& proxy, const entt::meta_any& value, uint64_t execution_count) mutable
    {
        entt::meta_any obj_var;
        if(parent_proxy.impl->getter(obj_var) && obj_var)
        {
            auto pinned_ptr = obj_var.cast<dotnet::object_pinned_ptr>();
            if(!pinned_ptr)
            {
                return false;
            }
            if(value.try_cast<entt::handle>())
            {
                // Recreate the invoker from the field/property name
                auto mono_obj = pinned_ptr->get_object();
                auto obj_type = mono_obj.get_type();
                if constexpr(is_property)
                {
                    auto property = obj_type.get_property(field_name);
                    auto invoker = dotnet::make_property_invoker<entt::entity>(property);
                    auto handle = value.cast<entt::handle>();
                    invoker.set_value(mono_obj, to_script_entity(handle));
                }
                else
                {
                    auto field = obj_type.get_field(field_name);
                    auto invoker = dotnet::make_field_invoker<entt::entity>(field);
                    auto handle = value.cast<entt::handle>();
                    invoker.set_value(mono_obj, to_script_entity(handle));
                }
                return parent_proxy.impl->setter(parent_proxy, obj_var, execution_count);
            }
        }
        return false;
    };
    
    return handle_proxy;
}

/**
 * @brief Creates a specialized proxy for asset handle fields in script objects
 * 
 * This handles the conversion between mono asset handles and engine asset handles,
 * including UID management and asset manager integration.
 */
template<typename T, typename Invoker>
auto make_asset_handle_proxy(const meta_any_proxy& obj_proxy, const Invoker& mutable_field, rtti::context& ctx) -> meta_any_proxy
{
    meta_any_proxy asset_proxy;
    asset_proxy.impl->parent = obj_proxy.impl;
    auto field_name = mutable_field.get_name();
    
    asset_proxy.impl->type_name = mutable_field.get_type().get_fullname();
    asset_proxy.impl->name = [&]()
    {
        const auto& parent_name = obj_proxy.impl->name;
        if(parent_name.empty())
        {
            return field_name;
        }
        return fmt::format("{}/{}", parent_name, field_name);
    }();
    asset_proxy.impl->getter = [obj_proxy, field_name, &ctx](entt::meta_any& result) mutable
    {
        entt::meta_any obj_var;
        if(obj_proxy.impl->getter(obj_var) && obj_var)
        {
            auto pinned_ptr = obj_var.cast<dotnet::object_pinned_ptr>();
            if(!pinned_ptr)
            {
                return false;
            }
            const auto& mono_obj = pinned_ptr->get_object();
            
            // Recreate the invoker from the field name
            auto obj_type = mono_obj.get_type();
            auto field = obj_type.get_field(field_name);
            auto invoker = dotnet::make_field_invoker<dotnet::object>(field);
            auto asset = get_script_asset<T>(ctx.get_cached<asset_manager>(), invoker.get_value(mono_obj));
            // Create an owned copy to avoid dangling references
            result = entt::meta_any{std::in_place_type<asset_handle<T>>, asset};
            return true;
        }
        return false;
    };
    
    asset_proxy.impl->setter = [parent_proxy = obj_proxy, field_name](meta_any_proxy& proxy, const entt::meta_any& value, uint64_t execution_count) mutable
    {
        entt::meta_any obj_var;
        if(parent_proxy.impl->getter(obj_var) && obj_var)
        {
            auto pinned_ptr = obj_var.cast<dotnet::object_pinned_ptr>();
            if(!pinned_ptr)
            {
                return false;
            }
            if(value.try_cast<asset_handle<T>>())
            {
                // Recreate the invoker from the field name
                auto mono_obj = pinned_ptr->get_object();
                const auto& obj_type = mono_obj.get_type();
                auto field = obj_type.get_field(field_name);
                auto invoker = dotnet::make_field_invoker<dotnet::object>(field);
                set_script_asset(mono_obj, invoker, value.cast<asset_handle<T>>());
                return parent_proxy.impl->setter(parent_proxy, obj_var, execution_count);
            }
        }
        return false;
    };
    
    return asset_proxy;
}

template<typename T>
struct mono_inspector
{
    /**
     * @brief Inspects a mono_object that directly represents a value of type T
     * 
     * This method is used when the mono_object itself is a value type (e.g., a boxed int32_t or math::vec2)
     * and should be inspected directly without going through fields/properties.
     * 
     * @param ctx The RTTI context
     * @param obj The mono_object to inspect (must be a value type representing T)
     * @param obj_proxy The proxy for the object
     * @param info Variable info
     * @return inspect_result The inspection result
     */
    static auto inspect_object(rtti::context& ctx,
                                dotnet::object& obj,
                                const meta_any_proxy& obj_proxy,
                                const var_info& info) -> inspect_result
    {
        inspect_result result;
  
        auto type = obj.get_type();

        if(!type.valid())
        {
            type = get_current_mono_type();
        }

        // Create a proxy that can get/set the value directly from/to the mono_object
        meta_any_proxy value_proxy;
        value_proxy.impl->parent = obj_proxy.impl;
        value_proxy.impl->type_name = type.get_fullname();
        value_proxy.impl->name = obj_proxy.impl->name;
        
        value_proxy.impl->getter = [parent_proxy = obj_proxy](entt::meta_any& result) mutable -> bool
        {
            entt::meta_any obj_var;
            if(parent_proxy.impl->getter(obj_var) && obj_var)
            {
                auto pinned_ptr = obj_var.cast<dotnet::object_pinned_ptr>();
                if(!pinned_ptr)
                {
                    return false;
                }
                const auto& mono_obj = pinned_ptr->get_object();
                T value = dotnet_converter<T>::from_managed(dotnet::get_managed_ptr(mono_obj));
                result = entt::meta_any{std::in_place_type<T>, value};
                return true;
            }
            return false;
        };
        
        value_proxy.impl->setter = [parent_proxy = obj_proxy, obj_type = type](meta_any_proxy& proxy, const entt::meta_any& value, uint64_t execution_count) mutable
        {
            entt::meta_any obj_var;
            if(parent_proxy.impl->getter(obj_var) && obj_var)
            {
                auto pinned_ptr = obj_var.cast<dotnet::object_pinned_ptr>();
                if(!pinned_ptr)
                {
                    return false;
                }
                if(value.try_cast<T>() )
                {
                    auto mono_obj = pinned_ptr->get_object();
                    auto type = mono_obj.get_type();
                    if(!type.valid())
                    {
                        type = obj_type;
                    }
                    if(type.is_string())
                    {
                        if(std::is_same<T, std::string>::value)
                        {
                            auto str = value.cast<std::string>();
                            auto new_mono_obj = dotnet::object(dotnet_converter<std::string>::to_managed(str));
                            auto new_pinned = dotnet::make_object_pinned(new_mono_obj);
                            obj_var = entt::meta_any{std::in_place_type<dotnet::object_pinned_ptr>, new_pinned};

                            return parent_proxy.impl->setter(parent_proxy, obj_var, execution_count);

                        }
                    }
                    else
                    {
                        auto mono_value = dotnet_converter<T>::to_managed(value.cast<T>());
                        // Boxing makes a new object: hand that one on, the pinned one still holds the old value.
                        mono_obj.box_value(mono_value, type);
                        auto new_pinned = dotnet::make_object_pinned(mono_obj);
                        obj_var = entt::meta_any{std::in_place_type<dotnet::object_pinned_ptr>, new_pinned};
                        return parent_proxy.impl->setter(parent_proxy, obj_var, execution_count);

                    }
                }
            }
            return false;
        };
        
        // Get current value through the proxy for inspection
        entt::meta_any var;
        if(!value_proxy.impl->getter(var))
        {
            return result;
        }
        
        // Use the existing inspection infrastructure
        result |= inspect_var(ctx, var, value_proxy, info);
        
        return result;
    }

    static auto inspect_field(rtti::context& ctx,
                                dotnet::object& obj,
                                const meta_any_proxy& obj_proxy,
                                dotnet::field& field,
                                const var_info& info) -> inspect_result
    {
        auto invoker = dotnet::make_field_invoker<T>(field);

        var_info field_info;
        field_info.is_property = true;
        field_info.read_only = ImGui::IsReadonly() || info.read_only || field.is_readonly() || field.is_const();

        // Use the new proxy system to enable undo/redo for script fields
        return inspect_invoker_with_proxy(ctx, obj, obj_proxy, field, field_info);
    }
    
    // New method that uses the proxy system for proper undo/redo support
    static auto inspect_invoker_with_proxy(rtti::context& ctx,
                                          dotnet::object& obj,
                                          const meta_any_proxy& obj_proxy,
                                          dotnet::field& field,
                                          const var_info& info) -> inspect_result
    {
        // Create script proxy wrapper
        mono_field_proxy<T> script_proxy(field);
        
        // Create meta_any_proxy that bridges to the script system
        auto field_proxy = make_script_proxy<T>(obj_proxy, script_proxy);
        
        // Get current value through the proxy for inspection
        entt::meta_any var;
        if(!field_proxy.impl->getter(var))
        {
            return {};
        }

        return inspect_member_value(ctx, var, field_proxy, info, script_proxy.get_name());
    }

    static auto inspect_property(rtti::context& ctx,
                                dotnet::object& obj,
                                const meta_any_proxy& obj_proxy,
                                dotnet::property& property,
                                const var_info& info) -> inspect_result
    {
        auto invoker = dotnet::make_property_invoker<T>(property);

        var_info field_info;
        field_info.is_property = true;
        field_info.read_only = ImGui::IsReadonly() || info.read_only || property.is_readonly();

        // Use the new proxy system to enable undo/redo for script properties
        return inspect_property_with_proxy(ctx, obj, obj_proxy, property, field_info);
    }

    // New method that uses the proxy system for proper undo/redo support
    static auto inspect_property_with_proxy(rtti::context& ctx,
                                            dotnet::object& obj,
                                            const meta_any_proxy& obj_proxy,
                                            dotnet::property& property,
                                            const var_info& info) -> inspect_result
    {
        // Create script proxy wrapper
        mono_property_proxy<T> script_proxy(property);
        
        // Create meta_any_proxy that bridges to the script system
        auto prop_proxy = make_script_proxy<T>(obj_proxy, script_proxy);
        
        // Get current value through the proxy for inspection
        entt::meta_any var;
        if(!prop_proxy.impl->getter(var))
        {
            return {};
        }

        return inspect_member_value(ctx, var, prop_proxy, info, script_proxy.get_name());
    }
};

/**
 * @brief The row of an enum member: a combo of its names, or for an enum marked [Flags] a combo with a check box for
 * each flag. A choice is one undo step.
 */
template<typename T>
struct mono_inspector_enum
{
    using mapping = std::vector<std::pair<T, std::string>>;

    static auto find_name(T value, const mapping& names) -> const std::string*
    {
        for(const auto& [entry_value, entry_name] : names)
        {
            if(entry_value == value)
            {
                return &entry_name;
            }
        }
        return nullptr;
    }

    /// What the combo shows: the value's name; for flags, the names of the single flags it holds, or Nothing.
    static auto get_preview(T value, const mapping& names, bool is_flags) -> std::string
    {
        if(const auto* name = find_name(value, names))
        {
            return *name;
        }
        if(is_flags && script_enum_to_bits(value) == 0)
        {
            return "Nothing";
        }
        const auto flags = is_flags ? get_script_flags_text(names, value) : std::string{};
        return flags.empty() ? std::to_string(static_cast<std::int64_t>(value)) : flags;
    }

    /// The names of the enum; returns whether a choice changed @p value.
    static auto draw_names(T& value, const mapping& names, const std::string& preview) -> bool
    {
        bool is_changed = false;
        if(ImGui::BeginCombo("##enum", preview.c_str()))
        {
            for(const auto& [entry_value, entry_name] : names)
            {
                const bool is_selected = entry_value == value;
                if(ImGui::Selectable(entry_name.c_str(), is_selected))
                {
                    is_changed = entry_value != value;
                    value = entry_value;
                }
                ImGui::DrawItemActivityOutline();
                if(is_selected)
                {
                    ImGui::SetItemDefaultFocus();
                }
            }
            ImGui::EndCombo();
        }
        ImGui::DrawItemActivityOutline();
        return is_changed;
    }

    /// Nothing, Everything and a check box for each named value; returns whether one changed @p value.
    static auto draw_flags(T& value, const mapping& names, const std::string& preview) -> bool
    {
        bool is_changed = false;
        if(ImGui::BeginCombo("##enum", preview.c_str()))
        {
            const auto bits = script_enum_to_bits(value);
            std::uint64_t all = 0;
            for(const auto& entry : names)
            {
                all |= script_enum_to_bits(entry.first);
            }
            if(ImGui::Selectable("Nothing", bits == 0))
            {
                is_changed = bits != 0;
                value = script_enum_from_bits<T>(0);
            }
            if(ImGui::Selectable("Everything", all != 0 && bits == all))
            {
                is_changed = bits != all;
                value = script_enum_from_bits<T>(all);
            }
            ImGui::Separator();
            for(const auto& [entry_value, entry_name] : names)
            {
                const auto entry_bits = script_enum_to_bits(entry_value);
                if(entry_bits == 0)
                {
                    continue;
                }
                bool is_set = (bits & entry_bits) == entry_bits;
                if(ImGui::Checkbox(entry_name.c_str(), &is_set))
                {
                    value = script_enum_from_bits<T>(is_set ? (bits | entry_bits) : (bits & ~entry_bits));
                    is_changed = true;
                }
            }
            ImGui::EndCombo();
        }
        ImGui::DrawItemActivityOutline();
        return is_changed;
    }

    template<typename ScriptProxy>
    static auto inspect_member(rtti::context& ctx,
                               dotnet::object& obj,
                               const meta_any_proxy& obj_proxy,
                               const ScriptProxy& script_proxy,
                               const mapping& names,
                               const var_info& info) -> inspect_result
    {
        auto member_proxy = make_script_proxy<T>(obj_proxy, script_proxy);
        const auto name = script_proxy.get_name();
        const bool is_flags = get_member_presentation(name).is_flags_enum;
        const T old_value = script_proxy.get_value(obj);
        T value = old_value;
        const std::string preview = get_preview(value, names, is_flags);

        property_layout layout;
        push_member_row(layout, name);
        inspect_result result;
        if(info.read_only)
        {
            ImGui::LabelText("##enum", "%s", preview.c_str());
            return result;
        }
        const bool is_changed = is_flags ? draw_flags(value, names, preview) : draw_names(value, names, preview);
        if(is_changed)
        {
            result.changed = true;
            result.edit_finished = true;
            const entt::meta_any old_var = entt::forward_as_meta(old_value);
            const entt::meta_any new_var = entt::forward_as_meta(value);
            auto& override_ctx = ctx.get_cached<prefab_override_context>();
            add_property_action(ctx, override_ctx, result, member_proxy, old_var, new_var, {});
        }
        return result;
    }

    static auto inspect_field(rtti::context& ctx,
                              dotnet::object& obj,
                              const meta_any_proxy& obj_proxy,
                              dotnet::field& field,
                              const var_info& info) -> inspect_result
    {
        var_info field_info;
        field_info.is_property = true;
        field_info.read_only = ImGui::IsReadonly() || info.read_only || field.is_readonly() || field.is_const();
        return inspect_member(ctx,
                              obj,
                              obj_proxy,
                              mono_field_proxy<T>(field),
                              field.get_type().get_enum_values<T>(),
                              field_info);
    }

    static auto inspect_property(rtti::context& ctx,
                                 dotnet::object& obj,
                                 const meta_any_proxy& obj_proxy,
                                 dotnet::property& property,
                                 const var_info& info) -> inspect_result
    {
        var_info field_info;
        field_info.is_property = true;
        field_info.read_only = ImGui::IsReadonly() || info.read_only || property.is_readonly();
        return inspect_member(ctx,
                              obj,
                              obj_proxy,
                              mono_property_proxy<T>(property),
                              property.get_type().get_enum_values<T>(),
                              field_info);
    }
};

template<>
struct mono_inspector<entt::handle>
{
    static auto inspect_object(rtti::context& ctx,
                               dotnet::object& obj,
                               const meta_any_proxy& obj_proxy,
                               const var_info& info) -> inspect_result
    {
        inspect_result result;
        
        // Create a proxy that can get/set the handle value directly from/to the mono_object
        meta_any_proxy handle_proxy;
        handle_proxy.impl->parent = obj_proxy.impl;
        handle_proxy.impl->type_name = obj.get_type().get_fullname();
        handle_proxy.impl->name = obj_proxy.impl->name;
        // As in make_entity_handle_proxy, the registry is the field's own.
        auto* const registry = ctx.get_cached<inspector_context>().inspected_registry;
        handle_proxy.impl->getter = [obj_proxy, registry](entt::meta_any& result) mutable -> bool
        {
            entt::meta_any obj_var;
            if(obj_proxy.impl->getter(obj_var) && obj_var)
            {
                auto pinned_ptr = obj_var.cast<dotnet::object_pinned_ptr>();
                if(!pinned_ptr)
                {
                    return false;
                }
                const auto& mono_obj = pinned_ptr->get_object();
                
                // Unbox the Entity value from the mono_object
                // Entity is a value type in C#, so we need to unbox it
                auto obj_type = mono_obj.get_type();
                if(!obj_type.is_valuetype())
                {
                    return false;
                }
                auto entity = dotnet_converter<entt::entity>::from_managed(dotnet::get_managed_ptr(mono_obj));                
                // Convert entity to handle using the scene
                if(registry == nullptr)
                {
                    return false;
                }
                const auto handle = from_script_entity(*registry, entity);
                
                result = entt::meta_any{std::in_place_type<entt::handle>, handle};
                return true;
            }
            return false;
        };
        
        handle_proxy.impl->setter = [parent_proxy = obj_proxy, &ctx](meta_any_proxy& proxy, const entt::meta_any& value, uint64_t execution_count) mutable
        {
            entt::meta_any obj_var;
            if(parent_proxy.impl->getter(obj_var) && obj_var)
            {
                auto pinned_ptr = obj_var.cast<dotnet::object_pinned_ptr>();
                if(!pinned_ptr)
                {
                    return false;
                }
                if(value.try_cast<entt::handle>())
                {
                    auto handle = value.cast<entt::handle>();
                    const auto entity = to_script_entity(handle);
                    
                    // Box the entity value back into the mono_object
                    auto mono_obj = pinned_ptr->get_object();
                    auto obj_type = mono_obj.get_type();
                    if(obj_type.is_valuetype())
                    {
                        auto mono_entity = dotnet_converter<entt::entity>::to_managed(entity);
                        mono_obj.box_value(mono_entity, obj_type);
                        obj_var = entt::meta_any{std::in_place_type<dotnet::object_pinned_ptr>, pinned_ptr};
                        return parent_proxy.impl->setter(parent_proxy, obj_var, execution_count);
                    }
                }
            }
            return false;
        };
        
        // Get current value through the proxy for inspection
        entt::meta_any var;
        if(!handle_proxy.impl->getter(var))
        {
            return result;
        }
        
        // Use the existing inspection infrastructure
        result |= inspect_var(ctx, var, handle_proxy, info);
        
        return result;
    }

    template<typename Invoker>
    static auto inspect_invoker(rtti::context& ctx,
                                dotnet::object& obj,
                                const meta_any_proxy& obj_proxy,
                                const Invoker& mutable_field,
                                const var_info& info) -> inspect_result
    {
        // Use the helper function to create a clean entity handle proxy
        auto handle_proxy = make_entity_handle_proxy(obj_proxy, mutable_field, ctx);

        // Get current value through the proxy for inspection
        entt::meta_any var;
        if(!handle_proxy.impl->getter(var))
        {
            return {};
        }

        return inspect_member_value(ctx, var, handle_proxy, info, mutable_field.get_name());
    }

    static auto inspect_field(rtti::context& ctx,
                              dotnet::object& obj,
                              const meta_any_proxy& obj_proxy,
                              dotnet::field& field,
                              const var_info& info) -> inspect_result
    {
        auto invoker = dotnet::make_field_invoker<entt::entity>(field);

        var_info field_info;
        field_info.is_property = true;
        field_info.read_only = ImGui::IsReadonly() || info.read_only || field.is_readonly() || field.is_const();

        return inspect_invoker(ctx, obj, obj_proxy, invoker, field_info);
    }

    static auto inspect_property(rtti::context& ctx,
                                 dotnet::object& obj,
                                 const meta_any_proxy& obj_proxy,
                                 dotnet::property& field,
                                 const var_info& info) -> inspect_result
    {
        auto invoker = dotnet::make_property_invoker<entt::entity>(field);

        var_info field_info;
        field_info.is_property = true;
        field_info.read_only = ImGui::IsReadonly() || info.read_only || field.is_readonly();

        return inspect_invoker(ctx, obj, obj_proxy, invoker, field_info);
    }
};

template<typename T>
struct mono_inspector<asset_handle<T>>
{
    static auto inspect_object(rtti::context& ctx,
                               dotnet::object& obj,
                               const meta_any_proxy& obj_proxy,
                               const var_info& info) -> inspect_result
    {
        inspect_result result;
        
        // Create a proxy that can get/set the asset handle value directly from/to the mono_object
        meta_any_proxy asset_proxy;
        asset_proxy.impl->parent = obj_proxy.impl;
        asset_proxy.impl->type_name = obj.get_type().get_fullname();
        asset_proxy.impl->name = obj_proxy.impl->name;
        asset_proxy.impl->getter = [obj_proxy, &ctx](entt::meta_any& result) mutable -> bool
        {
            entt::meta_any obj_var;
            if(obj_proxy.impl->getter(obj_var) && obj_var)
            {
                auto pinned_ptr = obj_var.cast<dotnet::object_pinned_ptr>();
                if(!pinned_ptr)
                {
                    return false;
                }
                // The mono_object itself is the asset reference.
                const auto& mono_obj = pinned_ptr->get_object();
                auto asset = get_script_asset<T>(ctx.get_cached<asset_manager>(), mono_obj);
                result = entt::meta_any{std::in_place_type<asset_handle<T>>, asset};
                return true;
            }
            return false;
        };
        
        asset_proxy.impl->setter = [parent_proxy = obj_proxy](meta_any_proxy& proxy, const entt::meta_any& value, uint64_t execution_count) mutable
        {
            entt::meta_any obj_var;
            if(parent_proxy.impl->getter(obj_var) && obj_var)
            {
                auto pinned_ptr = obj_var.cast<dotnet::object_pinned_ptr>();
                if(!pinned_ptr)
                {
                    return false;
                }
                if(value.try_cast<asset_handle<T>>())
                {
                    auto asset = value.cast<asset_handle<T>>();
                    auto mono_obj = pinned_ptr->get_object();
                    const auto& obj_type = mono_obj.get_type();

                    // Set the UID property on the asset handle object
                    if(!mono_obj.valid() && obj_type.valid())
                    {  
                        auto new_obj = obj_type.new_instance();
                        mono_obj = new_obj;
                    }
                    
                    if(mono_obj.valid())
                    {
                        auto prop = obj_type.get_property("uid");
                        if(prop.is_valid())
                        {
                            auto uid_prop = dotnet::make_property_invoker<hpp::uuid>(prop);
                            uid_prop.set_value(mono_obj, asset ? asset.uid() : hpp::uuid{});
                            obj_var = entt::meta_any{std::in_place_type<dotnet::object_pinned_ptr>, pinned_ptr};
                            return parent_proxy.impl->setter(parent_proxy, obj_var, execution_count);
                        }
                    }
                }
            }
            return false;
        };
        
        // Get current value through the proxy for inspection
        entt::meta_any var;
        if(!asset_proxy.impl->getter(var))
        {
            return result;
        }
        
        // Use the existing inspection infrastructure
        result |= inspect_var(ctx, var, asset_proxy, info);
        
        return result;
    }

    template<typename Invoker>
    static auto inspect_invoker(rtti::context& ctx,
                                dotnet::object& obj,
                                const meta_any_proxy& obj_proxy,
                                const Invoker& mutable_field,
                                const var_info& info) -> inspect_result
    {
        // Use the helper function to create a clean asset handle proxy
        auto asset_proxy = make_asset_handle_proxy<T>(obj_proxy, mutable_field, ctx);

        // Get current value through the proxy for inspection
        entt::meta_any var;
        if(!asset_proxy.impl->getter(var))
        {
            return {};
        }

        return inspect_member_value(ctx, var, asset_proxy, info, mutable_field.get_name());
    }

    static auto inspect_field(rtti::context& ctx,
                              dotnet::object& obj,
                              const meta_any_proxy& obj_proxy,
                              dotnet::field& field,
                              const var_info& info) -> inspect_result
    {
        auto invoker = dotnet::make_field_invoker<dotnet::object>(field);

        var_info field_info;
        field_info.is_property = true;
        field_info.read_only = ImGui::IsReadonly() || info.read_only || field.is_readonly() || field.is_const();

        return inspect_invoker(ctx, obj, obj_proxy, invoker, field_info);
    }

    static auto inspect_property(rtti::context& ctx,
                                 dotnet::object& obj,
                                 const meta_any_proxy& obj_proxy,
                                 dotnet::property& field,
                                 const var_info& info) -> inspect_result
    {
        auto invoker = dotnet::make_property_invoker<dotnet::object>(field);

        var_info field_info;
        field_info.is_property = true;
        field_info.read_only = ImGui::IsReadonly() || info.read_only || field.is_readonly();

        return inspect_invoker(ctx, obj, obj_proxy, invoker, field_info);
    }
};

/**
 * @brief The row of a Gradient member (Gradient.cs): the editor of the engine's color gradients, its keys written back
 * as the keys a script evaluates, linear between them.
 */
struct mono_inspector_gradient
{
    template<typename Member>
    static auto make_invoker(const Member& member)
    {
        if constexpr(std::is_same_v<Member, dotnet::field>)
        {
            return dotnet::make_field_invoker<dotnet::object>(member);
        }
        else
        {
            return dotnet::make_property_invoker<dotnet::object>(member);
        }
    }

    template<typename Member>
    static auto make_gradient_proxy(const meta_any_proxy& obj_proxy, const Member& member) -> meta_any_proxy
    {
        meta_any_proxy gradient_proxy;
        gradient_proxy.impl->parent = obj_proxy.impl;
        gradient_proxy.impl->type_name = member.get_type().get_fullname();
        gradient_proxy.impl->name = obj_proxy.impl->name.empty()
                                        ? member.get_name()
                                        : fmt::format("{}/{}", obj_proxy.impl->name, member.get_name());
        gradient_proxy.impl->getter = [obj_proxy, member](entt::meta_any& result) -> bool
        {
            entt::meta_any obj_var;
            if(!obj_proxy.impl->getter(obj_var) || !obj_var)
            {
                return false;
            }
            auto pinned_ptr = obj_var.cast<dotnet::object_pinned_ptr>();
            if(!pinned_ptr || !pinned_ptr->get_object().valid())
            {
                return false;
            }
            const auto gradient = make_invoker(member).get_value(pinned_ptr->get_object());
            result = entt::meta_any{std::in_place_type<math::gradient<math::color>>, read_script_gradient(gradient)};
            return true;
        };
        gradient_proxy.impl->setter =
            [parent_proxy = obj_proxy, member](meta_any_proxy& proxy, const entt::meta_any& value, uint64_t execution_count) mutable
        {
            entt::meta_any obj_var;
            if(!parent_proxy.impl->getter(obj_var) || !obj_var)
            {
                return false;
            }
            auto pinned_ptr = obj_var.cast<dotnet::object_pinned_ptr>();
            const auto* gradient = value.try_cast<math::gradient<math::color>>();
            if(!pinned_ptr || gradient == nullptr)
            {
                return false;
            }
            auto mono_obj = pinned_ptr->get_object();
            make_invoker(member).set_value(mono_obj, make_script_gradient_object(member.get_type(), *gradient));
            return parent_proxy.impl->setter(parent_proxy, obj_var, execution_count);
        };
        return gradient_proxy;
    }

    template<typename Member>
    static auto inspect_member(rtti::context& ctx,
                               const meta_any_proxy& obj_proxy,
                               const Member& member,
                               const var_info& info) -> inspect_result
    {
        auto gradient_proxy = make_gradient_proxy(obj_proxy, member);
        entt::meta_any var;
        if(!gradient_proxy.impl->getter(var))
        {
            return {};
        }
        return inspect_member_value(ctx, var, gradient_proxy, info, member.get_name());
    }

    static auto inspect_field(rtti::context& ctx,
                              dotnet::object& /*obj*/,
                              const meta_any_proxy& obj_proxy,
                              dotnet::field& field,
                              const var_info& info) -> inspect_result
    {
        var_info field_info;
        field_info.is_property = true;
        field_info.read_only = ImGui::IsReadonly() || info.read_only || field.is_readonly() || field.is_const();
        return inspect_member(ctx, obj_proxy, field, field_info);
    }

    static auto inspect_property(rtti::context& ctx,
                                 dotnet::object& /*obj*/,
                                 const meta_any_proxy& obj_proxy,
                                 dotnet::property& property,
                                 const var_info& info) -> inspect_result
    {
        var_info field_info;
        field_info.is_property = true;
        field_info.read_only = ImGui::IsReadonly() || info.read_only || property.is_readonly();
        return inspect_member(ctx, obj_proxy, property, field_info);
    }

    /// The row of a Gradient element of a list or a dictionary: an edit hands its collection a new Gradient.
    static auto inspect_object(rtti::context& ctx,
                               dotnet::object& obj,
                               const meta_any_proxy& obj_proxy,
                               const var_info& info) -> inspect_result
    {
        auto element_type = obj.get_type();
        if(!element_type.valid())
        {
            element_type = get_current_mono_type();
        }
        meta_any_proxy gradient_proxy;
        gradient_proxy.impl->parent = obj_proxy.impl;
        gradient_proxy.impl->type_name = element_type.get_fullname();
        gradient_proxy.impl->name = obj_proxy.impl->name;
        gradient_proxy.impl->getter = [obj_proxy](entt::meta_any& result) -> bool
        {
            entt::meta_any obj_var;
            if(!obj_proxy.impl->getter(obj_var) || !obj_var)
            {
                return false;
            }
            auto pinned_ptr = obj_var.cast<dotnet::object_pinned_ptr>();
            if(!pinned_ptr)
            {
                return false;
            }
            result = entt::meta_any{std::in_place_type<math::gradient<math::color>>,
                                    read_script_gradient(pinned_ptr->get_object())};
            return true;
        };
        gradient_proxy.impl->setter =
            [parent_proxy = obj_proxy,
             element_type](meta_any_proxy&, const entt::meta_any& value, uint64_t execution_count) mutable
        {
            const auto* gradient = value.try_cast<math::gradient<math::color>>();
            if(gradient == nullptr)
            {
                return false;
            }
            auto pinned_ptr = dotnet::make_object_pinned(make_script_gradient_object(element_type, *gradient));
            entt::meta_any obj_var{std::in_place_type<dotnet::object_pinned_ptr>, pinned_ptr};
            return parent_proxy.impl->setter(parent_proxy, obj_var, execution_count);
        };
        entt::meta_any var;
        if(!gradient_proxy.impl->getter(var))
        {
            return {};
        }
        return inspect_var(ctx, var, gradient_proxy, info);
    }
};

/// The attributes a script member hands to the inspector of its list or dictionary: its name, and its row's label and
/// tooltip as its attributes give them.
auto make_member_attributes(const std::string& name) -> entt::attributes
{
    const auto& presentation = get_member_presentation(name);
    entt::attributes attributes;
    attributes["name"] = name;
    attributes["pretty_name"] = presentation.get_label(name);
    if(!presentation.tooltip.empty())
    {
        attributes["tooltip"] = presentation.tooltip;
    }
    return attributes;
}

/**
 * @brief Inspector for collections (arrays and List<T>) with add/remove support
 */
struct mono_inspector_collection
{
    template<typename Invoker>
    static auto inspect_collection(rtti::context& ctx,
                                   dotnet::object& obj,
                                   const meta_any_proxy& obj_proxy,
                                   const Invoker& mutable_field,
                                   const dotnet::type& collection_type,
                                   const var_info& info) -> inspect_result
    {
        inspect_result result;
        
        auto val = mutable_field.get_value(obj);
        if (!val.valid())
        {
            return result;
        }
        
        bool is_array = collection_type.is_array();
        bool is_list = collection_type.is_list();
        
        if (!is_array && !is_list)
        {
            return result;
        }
        
        
        meta_any_proxy collection_proxy;
        collection_proxy.impl->parent = obj_proxy.impl;
        collection_proxy.impl->type_name = collection_type.get_fullname();
        collection_proxy.impl->name = [&]()
        {
            const auto& parent_name = obj_proxy.impl->name;
            auto field_name = mutable_field.get_name();
            if(parent_name.empty())
            {
                return field_name;
            }
            return fmt::format("{}/{}", parent_name, field_name);
        }();
        collection_proxy.impl->getter = [obj_proxy, mutable_field, is_array, is_list](entt::meta_any& result) mutable
        {
            entt::meta_any obj_var;
            if(obj_proxy.impl->getter(obj_var) && obj_var)
            {
                auto pinned_ptr = obj_var.cast<dotnet::object_pinned_ptr>();
                if(!pinned_ptr)
                {
                    return false;
                }
                const auto& mono_obj = pinned_ptr->get_object();
                auto collection_obj = mutable_field.get_value(mono_obj);


                if(is_array)
                {
                    auto array = dotnet::array<dotnet::object>(collection_obj);
                    auto array_vec = array.to_vector();
                    auto pinned_vec = dotnet::pin_vector_elements(array_vec);
                    result = pinned_vec;
                    return true;
                }
                if(is_list)
                {
                    auto list = dotnet::list<dotnet::object>(collection_obj);
                    auto list_vec = list.to_vector();
                    auto pinned_vec = dotnet::pin_vector_elements(list_vec);
                    result = pinned_vec;
                    return true;
                }

            }
            return false;
        };
        collection_proxy.impl->setter = [parent_proxy = obj_proxy, mutable_field, is_array, is_list](meta_any_proxy& proxy, const entt::meta_any& value, uint64_t execution_count) mutable
        {
            entt::meta_any obj_var;
            if(parent_proxy.impl->getter(obj_var) && obj_var)
            {
                auto pinned_ptr = obj_var.cast<dotnet::object_pinned_ptr>();
                if(!pinned_ptr)
                {
                    return false;
                }
                if(auto pinned_vec = value.try_cast<std::vector<dotnet::object_pinned_ptr>>())
                {
                    // Convert pinned pointers to mono_objects for setting
                    std::vector<dotnet::object> vec;
                    vec.reserve(pinned_vec->size());
                    for(const auto& pinned_elem : *pinned_vec)
                    {
                        if(pinned_elem)
                        {
                            vec.emplace_back(pinned_elem->get_object());
                        }
                        else
                        {
                            vec.emplace_back(dotnet::object());
                        }
                    }
                    
                    auto mono_obj = pinned_ptr->get_object();
                    
                    if(is_array)
                    {
                        auto element_type = mutable_field.get_type().get_element_type();

                        auto collection_obj = mutable_field.get_value(mono_obj);
                        
                        auto collection = dotnet::array<dotnet::object>(collection_obj);

                        if(!collection_obj.valid())
                        {
                            collection = dotnet::array<dotnet::object>(vec, element_type);
                        }
                        else
                        {
                            collection.set(vec, element_type, true);
                        }

                        mutable_field.set_value(mono_obj, collection);
                    }
                    if(is_list)
                    {
                        auto element_type = mutable_field.get_type().get_element_type();

                        auto collection_obj = mutable_field.get_value(mono_obj);
                        auto collection = dotnet::list<dotnet::object>(collection_obj);
                        
                        if(!collection_obj.valid())
                        {
                            collection = dotnet::list<dotnet::object>(vec, element_type);
                        }
                        else
                        {
                            collection.set(vec, element_type, true);
                        }

                        mutable_field.set_value(mono_obj, collection);
                    }
                    return parent_proxy.impl->setter(parent_proxy, obj_var, execution_count);
                }
            }
            return false;
        };


        auto meta_attribs = make_member_attributes(mutable_field.get_name());
        meta_attribs["is_fixed_size_array"] = is_array;
        auto custom = entt::make_custom<entt::attributes>(meta_attribs);
        {
            ImGui::PushID(mutable_field.get_name().c_str());
            
            if (is_array)
            {
                dotnet::array<dotnet::object> array(val);
                push_mono_type(array.get_element_type());
                auto array_vec = array.to_vector();
                auto pinned_vec = dotnet::pin_vector_elements(array_vec);
                entt::meta_any vec_var = entt::forward_as_meta(pinned_vec);
                result |= unravel::inspect_var(ctx, vec_var, collection_proxy, info, custom);
                pop_mono_type();
            }
            else if (is_list)
            {
                dotnet::list<dotnet::object> list(val);
                push_mono_type(list.get_element_type());
                auto list_vec = list.to_vector();
                auto pinned_vec = dotnet::pin_vector_elements(list_vec);
                entt::meta_any vec_var = entt::forward_as_meta(pinned_vec);
                result |= unravel::inspect_var(ctx, vec_var, collection_proxy, info, custom);
                pop_mono_type();
            }

            ImGui::PopID();
        }


        return result;
    }
    
    static auto inspect_field(rtti::context& ctx,
                             dotnet::object& obj,
                             const meta_any_proxy& obj_proxy,
                             dotnet::field& field,
                             const var_info& info) -> inspect_result
    {
        auto invoker = dotnet::make_field_invoker<dotnet::object>(field);
        auto field_type = field.get_type();
        
        var_info field_info;
        field_info.is_property = true;
        field_info.read_only = ImGui::IsReadonly() || info.read_only || field.is_readonly() || field.is_const();
        
        return inspect_collection(ctx, obj, obj_proxy, invoker, field_type, field_info);
    }
    
    static auto inspect_property(rtti::context& ctx,
                                dotnet::object& obj,
                                const meta_any_proxy& obj_proxy,
                                dotnet::property& property,
                                const var_info& info) -> inspect_result
    {
        auto invoker = dotnet::make_property_invoker<dotnet::object>(property);
        auto prop_type = property.get_type();
        
        var_info field_info;
        field_info.is_property = true;
        field_info.read_only = ImGui::IsReadonly() || info.read_only || property.is_readonly();
        
        return inspect_collection(ctx, obj, obj_proxy, invoker, prop_type, field_info);
    }
};

/// Calls the visitor with a value of the C++ type that matches the underlying type of the enum.
template<typename Visitor>
auto visit_enum_underlying_type(const dotnet::type& enum_type, Visitor&& visitor)
{
    const auto underlying_name = enum_type.get_enum_base_type().get_name();
    if(underlying_name == "SByte")
    {
        return visitor(std::int8_t{});
    }
    if(underlying_name == "Byte")
    {
        return visitor(std::uint8_t{});
    }
    if(underlying_name == "Int16")
    {
        return visitor(std::int16_t{});
    }
    if(underlying_name == "UInt16")
    {
        return visitor(std::uint16_t{});
    }
    if(underlying_name == "UInt32")
    {
        return visitor(std::uint32_t{});
    }
    if(underlying_name == "Int64")
    {
        return visitor(std::int64_t{});
    }
    if(underlying_name == "UInt64")
    {
        return visitor(std::uint64_t{});
    }
    return visitor(std::int32_t{});
}

/// Turns the keys of a C# dictionary into the keys of its editor copy, and back.
template<typename Key>
struct mono_dictionary_key
{
    static auto to_native(const dotnet::object& key) -> Key
    {
        return dotnet::unbox_value<Key>(key);
    }

    static auto to_managed(const Key& key, const dotnet::type& key_type) -> dotnet::object
    {
        return dotnet::box_value(key, key_type);
    }
};

template<>
struct mono_dictionary_key<std::string>
{
    static auto to_native(const dotnet::object& key) -> std::string
    {
        return dotnet_converter<std::string>::from_managed(dotnet::get_managed_ptr(key));
    }

    static auto to_managed(const std::string& key, const dotnet::type& key_type) -> dotnet::object
    {
        return dotnet::object(dotnet_converter<std::string>::to_managed(key));
    }
};

template<>
struct mono_dictionary_key<mono_enum_key>
{
    static auto to_native(const dotnet::object& key) -> mono_enum_key
    {
        const auto read_value = [&](auto underlying)
        {
            using underlying_type = decltype(underlying);
            return static_cast<std::int64_t>(dotnet::unbox_value<underlying_type>(key));
        };
        return {visit_enum_underlying_type(key.get_type(), read_value), key.get_type()};
    }

    static auto to_managed(const mono_enum_key& key, const dotnet::type& key_type) -> dotnet::object
    {
        const auto box_value = [&](auto underlying)
        {
            using underlying_type = decltype(underlying);
            return dotnet::box_value(static_cast<underlying_type>(key.value), key_type);
        };
        return visit_enum_underlying_type(key_type, box_value);
    }
};

/// The keys a new entry of a dictionary with enum keys may take: the values the enum names.
auto make_enum_key_candidates(const dotnet::type& enum_type) -> std::vector<entt::meta_any>
{
    std::vector<entt::meta_any> candidates;
    for(const auto& [value, name] : enum_type.get_enum_values<std::int64_t>())
    {
        candidates.emplace_back(mono_enum_key{value, enum_type});
    }
    return candidates;
}

/// The value of an entry just added. A type without a parameterless constructor cannot make one,
/// so its entry starts out null.
auto make_new_dictionary_value(const dotnet::type& value_type) -> dotnet::object
{
    try
    {
        return value_type.new_instance();
    }
    catch(const dotnet::exception&)
    {
        return {};
    }
}

/**
 * @brief Inspector for C# dictionaries. The map inspector shows an editor copy of the dictionary,
 * a std::map with the keys as C++ values and the values as objects; an edit writes the copy back.
 */
template<typename Key>
struct mono_inspector_dictionary
{
    using editor_map = std::map<Key, dotnet::object_pinned_ptr>;

    static auto to_editor_map(const dotnet::dictionary& dictionary) -> editor_map
    {
        editor_map map;
        for(const auto& entry : dictionary.to_vector())
        {
            map.emplace(mono_dictionary_key<Key>::to_native(entry.first), dotnet::make_object_pinned(entry.second));
        }
        return map;
    }

    /// Writes the editor copy into the dictionary the member holds, or into a new one when it
    /// holds none.
    template<typename Invoker>
    static void write_editor_map(const editor_map& map, dotnet::object& obj, const Invoker& member)
    {
        auto dictionary_obj = member.get_value(obj);
        const bool is_new = !dictionary_obj.valid();
        auto dictionary = is_new ? dotnet::dictionary::create(member.get_type()) : dotnet::dictionary(dictionary_obj);
        const auto key_type = dictionary.get_key_type();
        const auto value_type = dictionary.get_value_type();
        std::vector<dotnet::dictionary::entry> entries;
        entries.reserve(map.size());
        for(const auto& [key, value] : map)
        {
            // An entry the map inspector just added has no value object yet.
            auto value_obj = value ? value->get_object() : make_new_dictionary_value(value_type);
            entries.emplace_back(mono_dictionary_key<Key>::to_managed(key, key_type), std::move(value_obj));
        }
        dictionary.assign(entries);
        if(is_new)
        {
            member.set_value(obj, dictionary);
        }
    }

    template<typename Invoker>
    static auto make_dictionary_proxy(const meta_any_proxy& obj_proxy, const Invoker& member) -> meta_any_proxy
    {
        meta_any_proxy dictionary_proxy;
        dictionary_proxy.impl->parent = obj_proxy.impl;
        dictionary_proxy.impl->type_name = member.get_type().get_fullname();
        const auto& parent_name = obj_proxy.impl->name;
        dictionary_proxy.impl->name =
            parent_name.empty() ? member.get_name() : fmt::format("{}/{}", parent_name, member.get_name());
        dictionary_proxy.impl->getter = [obj_proxy, member](entt::meta_any& result) mutable
        {
            entt::meta_any obj_var;
            if(!obj_proxy.impl->getter(obj_var) || !obj_var)
            {
                return false;
            }
            auto pinned_ptr = obj_var.cast<dotnet::object_pinned_ptr>();
            if(!pinned_ptr)
            {
                return false;
            }
            auto dictionary_obj = member.get_value(pinned_ptr->get_object());
            if(!dictionary_obj.valid())
            {
                return false;
            }
            result = to_editor_map(dotnet::dictionary(dictionary_obj));
            return true;
        };
        dictionary_proxy.impl->setter =
            [parent_proxy = obj_proxy, member](meta_any_proxy& proxy, const entt::meta_any& value, uint64_t execution_count) mutable
        {
            const auto* map = value.try_cast<editor_map>();
            entt::meta_any obj_var;
            if(map == nullptr || !parent_proxy.impl->getter(obj_var) || !obj_var)
            {
                return false;
            }
            auto pinned_ptr = obj_var.cast<dotnet::object_pinned_ptr>();
            if(!pinned_ptr)
            {
                return false;
            }
            auto mono_obj = pinned_ptr->get_object();
            write_editor_map(*map, mono_obj, member);
            return parent_proxy.impl->setter(parent_proxy, obj_var, execution_count);
        };
        return dictionary_proxy;
    }

    template<typename Invoker>
    static auto inspect(rtti::context& ctx,
                        dotnet::object& obj,
                        const meta_any_proxy& obj_proxy,
                        const Invoker& member,
                        const var_info& info) -> inspect_result
    {
        auto dictionary_obj = member.get_value(obj);
        if(!dictionary_obj.valid())
        {
            return {};
        }
        dotnet::dictionary dictionary(dictionary_obj);
        auto attributes = make_member_attributes(member.get_name());
        if constexpr(std::is_same_v<Key, mono_enum_key>)
        {
            attributes[ASSOCIATIVE_KEY_CANDIDATES_ATTRIBUTE] = make_enum_key_candidates(dictionary.get_key_type());
        }
        auto custom = entt::make_custom<entt::attributes>(attributes);
        auto map = to_editor_map(dictionary);
        entt::meta_any map_var = entt::forward_as_meta(map);

        inspect_result result{};
        ImGui::PushID(member.get_name().c_str());
        // A null value takes its type from here.
        push_mono_type(dictionary.get_value_type());
        result |= unravel::inspect_var(ctx, map_var, make_dictionary_proxy(obj_proxy, member), info, custom);
        pop_mono_type();
        ImGui::PopID();
        return result;
    }
};

/**
 * @brief Inspector for C# dictionaries of any key type: picks the editor copy that fits the key
 * type. A dictionary whose keys have no C++ counterpart only shows how many entries it has.
 */
struct mono_inspector_dictionary_member
{
    static auto inspect_field(rtti::context& ctx,
                              dotnet::object& obj,
                              const meta_any_proxy& obj_proxy,
                              dotnet::field& field,
                              const var_info& info) -> inspect_result
    {
        var_info field_info;
        field_info.is_property = true;
        field_info.read_only = ImGui::IsReadonly() || info.read_only || field.is_readonly() || field.is_const();
        return inspect(ctx, obj, obj_proxy, dotnet::make_field_invoker<dotnet::object>(field), field_info);
    }

    static auto inspect_property(rtti::context& ctx,
                                 dotnet::object& obj,
                                 const meta_any_proxy& obj_proxy,
                                 dotnet::property& property,
                                 const var_info& info) -> inspect_result
    {
        var_info property_info;
        property_info.is_property = true;
        property_info.read_only = ImGui::IsReadonly() || info.read_only || property.is_readonly();
        return inspect(ctx, obj, obj_proxy, dotnet::make_property_invoker<dotnet::object>(property), property_info);
    }

private:
    template<typename Invoker>
    static auto inspect(rtti::context& ctx,
                        dotnet::object& obj,
                        const meta_any_proxy& obj_proxy,
                        const Invoker& member,
                        const var_info& info) -> inspect_result
    {
        using inspect_function =
            inspect_result (*)(rtti::context&, dotnet::object&, const meta_any_proxy&, const Invoker&, const var_info&);

        // clang-format off
        static const std::map<std::string, inspect_function> reg = {
            {"SByte",   &mono_inspector_dictionary<std::int8_t>::template inspect<Invoker>},
            {"Byte",    &mono_inspector_dictionary<std::uint8_t>::template inspect<Invoker>},
            {"Int16",   &mono_inspector_dictionary<std::int16_t>::template inspect<Invoker>},
            {"UInt16",  &mono_inspector_dictionary<std::uint16_t>::template inspect<Invoker>},
            {"Int32",   &mono_inspector_dictionary<std::int32_t>::template inspect<Invoker>},
            {"UInt32",  &mono_inspector_dictionary<std::uint32_t>::template inspect<Invoker>},
            {"Int64",   &mono_inspector_dictionary<std::int64_t>::template inspect<Invoker>},
            {"UInt64",  &mono_inspector_dictionary<std::uint64_t>::template inspect<Invoker>},
            {"Boolean", &mono_inspector_dictionary<bool>::template inspect<Invoker>},
            {"Single",  &mono_inspector_dictionary<float>::template inspect<Invoker>},
            {"Double",  &mono_inspector_dictionary<double>::template inspect<Invoker>},
            {"String",  &mono_inspector_dictionary<std::string>::template inspect<Invoker>},
        };
        // clang-format on

        const auto arguments = member.get_type().get_generic_arguments();
        const dotnet::type key_type = arguments.empty() ? dotnet::type{} : arguments.front();
        if(key_type.is_enum())
        {
            return mono_inspector_dictionary<mono_enum_key>::inspect(ctx, obj, obj_proxy, member, info);
        }
        auto it = reg.find(key_type.get_name());
        if(it != reg.end())
        {
            return it->second(ctx, obj, obj_proxy, member, info);
        }
        return inspect_unsupported(obj, member, key_type);
    }

    template<typename Invoker>
    static auto inspect_unsupported(dotnet::object& obj, const Invoker& member, const dotnet::type& key_type)
        -> inspect_result
    {
        auto dictionary_obj = member.get_value(obj);
        if(!dictionary_obj.valid())
        {
            return {};
        }
        property_layout layout;
        push_member_row(layout, member.get_name());
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("%zu entries - %s keys are not supported",
                            dotnet::dictionary(dictionary_obj).size(),
                            key_type.get_name().c_str());
        return {};
    }
};

auto inspector_mono_object::inspect(rtti::context& ctx,
                                    entt::meta_any& var,
                                    const meta_any_proxy& var_proxy,
                                    const var_info& info,
                                    const entt::meta_custom& custom) -> inspect_result
{


    meta_any_proxy obj_proxy;
    obj_proxy.impl->parent = var_proxy.impl;
    obj_proxy.impl->type_name = entt::get_pretty_name(var.type());
    obj_proxy.impl->name = var_proxy.impl->name;
    obj_proxy.impl->getter = [parent_proxy = var_proxy](entt::meta_any& result) -> bool
    {
        entt::meta_any var;
        if(parent_proxy.impl->getter(var) && var)
        {
            auto pinned_ptr = var.cast<dotnet::object_pinned_ptr>();
            if(!pinned_ptr)
            {
                return false;
            }
            result = entt::meta_any{std::in_place_type<dotnet::object_pinned_ptr>, pinned_ptr};
            return true;
        }
        return false;
    };
    obj_proxy.impl->setter = [parent_proxy = var_proxy](meta_any_proxy& proxy, const entt::meta_any& value, uint64_t execution_count) mutable
    {
        entt::meta_any var;
        if(proxy.impl->getter(var) && var)
        {
            var.assign(value);
            return parent_proxy.impl->setter(parent_proxy, var, execution_count);
        }
        return false;
    };

 
    auto pinned_ptr = var.cast<dotnet::object_pinned_ptr>();
    if(!pinned_ptr)
    {
        return {};
    }
    if(auto drawn = draw_script_element_with_drawer(ctx))
    {
        return *drawn;
    }
    const drawn_mono_object_scope drawn_object(pinned_ptr.get());
    const auto& data = pinned_ptr->get_object();

    inspect_result result{};
    auto type = data.get_type();

    if(!type.valid())
    {
        type = get_current_mono_type();
    }

    if(!data.valid() && !type.valid())
    {
        // Fallback to unknown type display
        var_info field_info;
        field_info.is_property = true;
        field_info.read_only = true;
        std::string unknown_text;
        unknown_text = "null(object)";
        entt::meta_any unknown_var = entt::forward_as_meta(unknown_text);
        auto unknown_var_proxy = make_proxy(unknown_var);
        {
            property_layout layout(unknown_var_proxy.impl->name);
            result |= inspect_var(ctx, unknown_var, unknown_var_proxy, field_info);
        }
        return result;
    
    }

    using mono_object_inspector = std::function<inspect_result(rtti::context& ctx,
                                                                    dotnet::object& obj,
                                                                    const meta_any_proxy& obj_proxy,
                                                                    const var_info& info)>;
    
    auto get_object_inspector = [](const std::string& type_name) -> const mono_object_inspector&
    {
        // clang-format off
        static std::map<std::string, mono_object_inspector> reg = {
            {"SByte",   &mono_inspector<int8_t>::inspect_object},
            {"Byte",    &mono_inspector<uint8_t>::inspect_object},
            {"Int16",   &mono_inspector<int16_t>::inspect_object},
            {"UInt16",  &mono_inspector<uint16_t>::inspect_object},
            {"Int32",   &mono_inspector<int32_t>::inspect_object},
            {"UInt32",  &mono_inspector<uint32_t>::inspect_object},
            {"Int64",   &mono_inspector<int64_t>::inspect_object},
            {"UInt64",  &mono_inspector<uint64_t>::inspect_object},
            {"Boolean", &mono_inspector<bool>::inspect_object},
            {"Single",  &mono_inspector<float>::inspect_object},
            {"Double",  &mono_inspector<double>::inspect_object},
            {"Char",    &mono_inspector<char16_t>::inspect_object},
            {"String",  &mono_inspector<std::string>::inspect_object},
            {"Entity",  &mono_inspector<entt::handle>::inspect_object},
            {"Vector2", &mono_inspector<math::vec2>::inspect_object},
            {"Vector3", &mono_inspector<math::vec3>::inspect_object},
            {"Vector4", &mono_inspector<math::vec4>::inspect_object},
            {"Quaternion", &mono_inspector<math::quat>::inspect_object},
            {"Color", &mono_inspector<math::color>::inspect_object},
            {"LayerMask", &mono_inspector<layer_mask>::inspect_object},
            {"Texture",         &mono_inspector<asset_handle<gfx::texture>>::inspect_object},
            {"Material",        &mono_inspector<asset_handle<material>>::inspect_object},
            {"Mesh",            &mono_inspector<asset_handle<mesh>>::inspect_object},
            {"AnimationClip",   &mono_inspector<asset_handle<animation_clip>>::inspect_object},
            {"AnimationController", &mono_inspector<asset_handle<animation_controller>>::inspect_object},
            {"Prefab",          &mono_inspector<asset_handle<prefab>>::inspect_object},
            {"Scene",           &mono_inspector<asset_handle<scene_prefab>>::inspect_object},
            {"PhysicsMaterial", &mono_inspector<asset_handle<physics_material>>::inspect_object},
            {"Destructible",    &mono_inspector<asset_handle<destructible>>::inspect_object},
            {"AudioClip",       &mono_inspector<asset_handle<audio_clip>>::inspect_object},
            {"VideoClip",       &mono_inspector<asset_handle<video_clip>>::inspect_object},
            {"Font",            &mono_inspector<asset_handle<font>>::inspect_object},
            {"Gradient",        &mono_inspector_gradient::inspect_object},
        };
        // clang-format on

        auto it = reg.find(type_name);
        if(it != reg.end())
        {
            return it->second;
        }
        static const mono_object_inspector empty;
        return empty;
    };



    using mono_field_inspector = std::function<inspect_result(rtti::context&,
                                                              dotnet::object&,
                                                              const meta_any_proxy& obj_proxy,
                                                              dotnet::field&,
                                                              const var_info&)>;

    auto get_field_inspector = [](const std::string& type_name) -> const mono_field_inspector&
    {
        // clang-format off
        static std::map<std::string, mono_field_inspector> reg = {
            {"SByte",   &mono_inspector<int8_t>::inspect_field},
            {"Byte",    &mono_inspector<uint8_t>::inspect_field},
            {"Int16",   &mono_inspector<int16_t>::inspect_field},
            {"UInt16",  &mono_inspector<uint16_t>::inspect_field},
            {"Int32",   &mono_inspector<int32_t>::inspect_field},
            {"UInt32",  &mono_inspector<uint32_t>::inspect_field},
            {"Int64",   &mono_inspector<int64_t>::inspect_field},
            {"UInt64",  &mono_inspector<uint64_t>::inspect_field},
            {"Boolean", &mono_inspector<bool>::inspect_field},
            {"Single",  &mono_inspector<float>::inspect_field},
            {"Double",  &mono_inspector<double>::inspect_field},
            {"Char",    &mono_inspector<char16_t>::inspect_field},
            {"String",  &mono_inspector<std::string>::inspect_field},
            {"Entity",  &mono_inspector<entt::handle>::inspect_field},
            {"Vector2", &mono_inspector<math::vec2>::inspect_field},
            {"Vector3", &mono_inspector<math::vec3>::inspect_field},
            {"Vector4", &mono_inspector<math::vec4>::inspect_field},
            {"Quaternion", &mono_inspector<math::quat>::inspect_field},
            {"Color", &mono_inspector<math::color>::inspect_field},
            {"LayerMask", &mono_inspector<layer_mask>::inspect_field},
            {"Texture",         &mono_inspector<asset_handle<gfx::texture>>::inspect_field},
            {"Material",        &mono_inspector<asset_handle<material>>::inspect_field},
            {"Mesh",            &mono_inspector<asset_handle<mesh>>::inspect_field},
            {"AnimationClip",   &mono_inspector<asset_handle<animation_clip>>::inspect_field},
            {"AnimationController", &mono_inspector<asset_handle<animation_controller>>::inspect_field},
            {"Prefab",          &mono_inspector<asset_handle<prefab>>::inspect_field},
            {"Scene",           &mono_inspector<asset_handle<scene_prefab>>::inspect_field},
            {"PhysicsMaterial", &mono_inspector<asset_handle<physics_material>>::inspect_field},
            {"Destructible",    &mono_inspector<asset_handle<destructible>>::inspect_field},
            {"AudioClip",       &mono_inspector<asset_handle<audio_clip>>::inspect_field},
            {"VideoClip",       &mono_inspector<asset_handle<video_clip>>::inspect_field},
            {"Font",            &mono_inspector<asset_handle<font>>::inspect_field},
            {"Gradient",        &mono_inspector_gradient::inspect_field},
        };
        // clang-format on

        auto it = reg.find(type_name);
        if(it != reg.end())
        {
            return it->second;
        }
        static const mono_field_inspector empty;
        return empty;
    };

    auto get_enum_field_inspector = [](const std::string& type_name) -> const mono_field_inspector&
    {
        // clang-format off
        static std::map<std::string, mono_field_inspector> reg = {
          {"SByte",   &mono_inspector_enum<int8_t>::inspect_field},
          {"Byte",    &mono_inspector_enum<uint8_t>::inspect_field},
          {"Int16",   &mono_inspector_enum<int16_t>::inspect_field},
          {"UInt16",  &mono_inspector_enum<uint16_t>::inspect_field},
          {"Int32",   &mono_inspector_enum<int32_t>::inspect_field},
          {"UInt32",  &mono_inspector_enum<uint32_t>::inspect_field},
          {"Int64",   &mono_inspector_enum<int64_t>::inspect_field},
          {"UInt64",  &mono_inspector_enum<uint64_t>::inspect_field},
        };
        // clang-format on

        auto it = reg.find(type_name);
        if(it != reg.end())
        {
            return it->second;
        }
        static const mono_field_inspector empty;
        return empty;
    };


    auto& script_sys = ctx.get_cached<script_system>();
    bool should_inspect = pinned_ptr.get() == get_script_member_owner() || type.is_serializable() ||
                          type.is_derived_from(script_sys.get_scriptable_component_base_type());

    auto object_inspector = get_object_inspector(type.get_name());
    if(object_inspector)
    {
        // object_inspector expects dotnet::object&, so we need to use mutate_pinned
        // However, since inspect_object typically only reads, we can use get_object()
        // But to be safe and allow mutations, we'll create a temporary mutable reference
        auto mono_obj = pinned_ptr->get_object();
        result |= object_inspector(ctx, mono_obj, obj_proxy, info);
    }
    else if(should_inspect)
    {
        if(!data.valid())
        {
            // if(ImGui::Button("New"))
            // {
            //     auto new_data = type.new_instance();
            //     pinned_ptr->lock(new_data);
            //     result.changed = true;
            //     result.edit_finished = result.changed;
            //     return result;
            // }
            
            // ImGui::SameLine();
            // Object is null, show as read-only field
            var_info field_info;
            field_info.is_property = true;
            field_info.read_only = true;

            std::string null_text = "null (" + type.get_name() + ")";
            entt::meta_any null_var = entt::forward_as_meta(null_text);
            auto null_var_proxy = make_proxy(null_var);
            
            {
                result |= inspect_var(ctx, null_var, null_var_proxy, field_info);
            }

            return result;
        }

        // if(ImGui::Button("Null"))
        // {
        //     pinned_ptr->unlock();
        //     pinned_ptr->lock(dotnet::object());

        //     result.changed = true;
        //     result.edit_finished = result.changed;
        //     return result;
        // }

        // ImGui::SameLine();

        using mono_property_inspector = std::function<inspect_result(rtti::context&,
                                                                    dotnet::object&,
                                                                    const meta_any_proxy& obj_proxy,
                                                                    dotnet::property&,
                                                                    const var_info&)>;

        auto get_property_inspector = [](const std::string& type_name) -> const mono_property_inspector&
        {
            // clang-format off
            static std::map<std::string, mono_property_inspector> reg = {
                {"SByte",   &mono_inspector<int8_t>::inspect_property},
                {"Byte",    &mono_inspector<uint8_t>::inspect_property},
                {"Int16",   &mono_inspector<int16_t>::inspect_property},
                {"UInt16",  &mono_inspector<uint16_t>::inspect_property},
                {"Int32",   &mono_inspector<int32_t>::inspect_property},
                {"UInt32",  &mono_inspector<uint32_t>::inspect_property},
                {"Int64",   &mono_inspector<int64_t>::inspect_property},
                {"UInt64",  &mono_inspector<uint64_t>::inspect_property},
                {"Boolean", &mono_inspector<bool>::inspect_property},
                {"Single",  &mono_inspector<float>::inspect_property},
                {"Double",  &mono_inspector<double>::inspect_property},
                {"Char",    &mono_inspector<char16_t>::inspect_property},
                {"String",  &mono_inspector<std::string>::inspect_property},
                {"Entity",  &mono_inspector<entt::handle>::inspect_property},
                {"Vector2",  &mono_inspector<math::vec2>::inspect_property},
                {"Vector3",  &mono_inspector<math::vec3>::inspect_property},
                {"Vector4",  &mono_inspector<math::vec4>::inspect_property},
                {"Quaternion",  &mono_inspector<math::quat>::inspect_property},
                {"Color",  &mono_inspector<math::color>::inspect_property},
                {"LayerMask",  &mono_inspector<layer_mask>::inspect_property},
                {"Texture",         &mono_inspector<asset_handle<gfx::texture>>::inspect_property},
                {"Material",        &mono_inspector<asset_handle<material>>::inspect_property},
                {"Mesh",            &mono_inspector<asset_handle<mesh>>::inspect_property},
                {"AnimationClip",   &mono_inspector<asset_handle<animation_clip>>::inspect_property},
                {"AnimationController", &mono_inspector<asset_handle<animation_controller>>::inspect_property},
                {"Prefab",          &mono_inspector<asset_handle<prefab>>::inspect_property},
                {"Scene",           &mono_inspector<asset_handle<scene_prefab>>::inspect_property},
                {"PhysicsMaterial", &mono_inspector<asset_handle<physics_material>>::inspect_property},
                {"Destructible",    &mono_inspector<asset_handle<destructible>>::inspect_property},
                {"AudioClip",       &mono_inspector<asset_handle<audio_clip>>::inspect_property},
                {"VideoClip",       &mono_inspector<asset_handle<video_clip>>::inspect_property},
                {"Font",            &mono_inspector<asset_handle<font>>::inspect_property},
                {"Gradient",        &mono_inspector_gradient::inspect_property},
            };
            // clang-format on

            auto it = reg.find(type_name);
            if(it != reg.end())
            {
                return it->second;
            }
            static const mono_property_inspector empty;
            return empty;
        };

        auto get_enum_property_inspector = [](const std::string& type_name) -> const mono_property_inspector&
        {
            // clang-format off
            static std::map<std::string, mono_property_inspector> reg = {
            {"SByte",   &mono_inspector_enum<int8_t>::inspect_property},
            {"Byte",    &mono_inspector_enum<uint8_t>::inspect_property},
            {"Int16",   &mono_inspector_enum<int16_t>::inspect_property},
            {"UInt16",  &mono_inspector_enum<uint16_t>::inspect_property},
            {"Int32",   &mono_inspector_enum<int32_t>::inspect_property},
            {"UInt32",  &mono_inspector_enum<uint32_t>::inspect_property},
            {"Int64",   &mono_inspector_enum<int64_t>::inspect_property},
            {"UInt64",  &mono_inspector_enum<uint64_t>::inspect_property},
            };
            // clang-format on

            auto it = reg.find(type_name);
            if(it != reg.end())
            {
                return it->second;
            }
            static const mono_property_inspector empty;
            return empty;
        };

        // A custom editor's PropertyField or DrawPropertiesExcluding limits the members drawn; the objects the members
        // hold are drawn with what is left of it.
        const script_member_filter filter = get_current_script_member_filter();
        bool passes_through = false;

        // A field's row, or its section when it holds a nested object.
        auto draw_field = [&](dotnet::field& field, const script_member_presentation& presentation, bool has_rows_above)
        {
            const auto& field_type = field.get_type();
            auto mono_obj = pinned_ptr->get_object();
            if(const auto& field_inspector = get_field_inspector(field_type.get_name()))
            {
                result |= field_inspector(ctx, mono_obj, obj_proxy, field, info);
            }
            else if(field_type.is_enum())
            {
                if(const auto& enum_inspector = get_enum_field_inspector(field_type.get_enum_base_type().get_name()))
                {
                    result |= enum_inspector(ctx, mono_obj, obj_proxy, field, info);
                }
            }
            else if(field_type.is_array() || field_type.is_list())
            {
                result |= mono_inspector_collection::inspect_field(ctx, mono_obj, obj_proxy, field, info);
            }
            else if(field_type.is_dictionary())
            {
                result |= mono_inspector_dictionary_member::inspect_field(ctx, mono_obj, obj_proxy, field, info);
            }
            else if(field_type.is_serializable())
            {
                auto invoker = dotnet::make_field_invoker<dotnet::object>(field);
                auto nested_obj = invoker.get_value(mono_obj);
                if(nested_obj.valid())
                {
                    auto nested_pinned = dotnet::make_object_pinned(nested_obj);
                    auto nested_proxy = make_nested_object_proxy(obj_proxy, invoker);
                    const nested_object_layout layout{.name = field.get_name(),
                                                      .label = presentation.get_label(field.get_name()),
                                                      .is_foldable = presentation.is_foldable && !passes_through,
                                                      .has_header = !presentation.headers.empty() || passes_through,
                                                      .has_rows_above = has_rows_above};
                    result |= inspect_serializable_object(ctx, nested_pinned, nested_proxy, layout, info);
                }
                else
                {
                    result |= inspect_null_member(ctx, field.get_name(), field_type);
                }
            }
        };

        // A property's row, or its section when it holds a nested object. Its getter is the script's own code: a
        // throw shows in the row.
        auto draw_property = [&](dotnet::property& prop, const script_member_presentation& presentation, bool has_rows_above)
        {
            const auto& prop_type = prop.get_type();
            const auto prop_name = prop.get_name();
            auto mono_obj = pinned_ptr->get_object();
            const auto guarded = [&](auto&& inspect)
            {
                result |= inspect_property_guarded(ctx, prop_name, inspect);
            };
            if(const auto& property_inspector = get_property_inspector(prop_type.get_name()))
            {
                guarded(
                    [&]()
                    {
                        return property_inspector(ctx, mono_obj, obj_proxy, prop, info);
                    });
            }
            else if(prop_type.is_enum())
            {
                if(const auto& enum_inspector = get_enum_property_inspector(prop_type.get_enum_base_type().get_name()))
                {
                    guarded(
                        [&]()
                        {
                            return enum_inspector(ctx, mono_obj, obj_proxy, prop, info);
                        });
                }
            }
            else if(prop_type.is_array() || prop_type.is_list())
            {
                guarded(
                    [&]()
                    {
                        return mono_inspector_collection::inspect_property(ctx, mono_obj, obj_proxy, prop, info);
                    });
            }
            else if(prop_type.is_dictionary())
            {
                guarded(
                    [&]()
                    {
                        return mono_inspector_dictionary_member::inspect_property(ctx, mono_obj, obj_proxy, prop, info);
                    });
            }
            else if(prop_type.is_serializable())
            {
                auto invoker = dotnet::make_property_invoker<dotnet::object>(prop);
                dotnet::object nested_obj;
                bool is_read = false;
                guarded(
                    [&]() -> inspect_result
                    {
                        nested_obj = invoker.get_value(mono_obj);
                        is_read = true;
                        return {};
                    });
                if(!is_read)
                {
                    return;
                }
                if(nested_obj.valid())
                {
                    auto nested_pinned = dotnet::make_object_pinned(nested_obj);
                    auto nested_proxy = make_nested_property_proxy(obj_proxy, invoker);
                    const nested_object_layout layout{.name = prop_name,
                                                      .label = presentation.get_label(prop_name),
                                                      .is_foldable = presentation.is_foldable && !passes_through,
                                                      .has_header = !presentation.headers.empty() || passes_through,
                                                      .has_rows_above = has_rows_above};
                    result |= inspect_serializable_object(ctx, nested_pinned, nested_proxy, layout, info);
                }
                else
                {
                    result |= inspect_null_member(ctx, prop_name, prop_type);
                }
            }
        };

        auto& override_ctx = ctx.get_cached<prefab_override_context>();
        // Only a script component's members have menu items: its commands run on the entities that carry it.
        const bool has_commands = type.is_derived_from(script_sys.get_scriptable_component_base_type());
        // A script's values are named from it down.
        hpp::optional<script_root_scope> script_root;
        if(has_commands)
        {
            script_root.emplace(override_ctx.row_segments.size());
        }
        auto& custom_editors = ctx.get_cached<editor_script_system>().get_custom_editors();
        bool has_rows_above = false;
        for(const auto& member : get_members_to_draw(get_script_member_listing(ctx, type, is_debug_view()), filter))
        {
            if(!filter.allows(member.name))
            {
                continue;
            }
            // A row a custom editor draws with its own label shows that label.
            script_member_presentation relabeled;
            const bool is_relabeled = filter.path.size() == 1 && !filter.label.empty();
            if(is_relabeled)
            {
                relabeled = *member.presentation;
                relabeled.label = filter.label;
            }
            const auto& presentation = is_relabeled ? relabeled : *member.presentation;
            const script_member_state state = evaluate_script_member_state(presentation, data);
            // A member a custom editor asks for by name shows whatever its conditions say.
            if(!state.is_shown && filter.path.empty())
            {
                continue;
            }
            passes_through = filter.passes_through();
            ImGui::PushID(member.name.c_str());
            if(!passes_through)
            {
                draw_member_decorations(presentation, has_rows_above);
            }
            ImGui::PushReadonly(!member.is_public || presentation.is_read_only || !state.is_enabled);
            override_ctx.push_segment(member.name, member.name);
            {
                hpp::optional<script_member_filter_push> nested_filter;
                if(filter.is_active())
                {
                    nested_filter.emplace(filter.get_nested());
                }
                const drawn_script_member_scope drawn_member(
                    {pinned_ptr.get(),
                     member.name,
                     &presentation,
                     has_commands ? make_field_menu_items(ctx, type, member.name) : std::function<void()>{}});
                // A C# drawer draws the member's row, or the rows of its list's elements; a member the path only
                // passes through draws its default rows.
                const auto drawer = member.is_public && !passes_through
                                        ? custom_editors.find_member_drawer(type, member.name)
                                        : member_drawer::none;
                hpp::optional<inspect_result> drawn;
                if(drawer == member_drawer::row)
                {
                    drawn = draw_script_member_with_drawer(ctx, presentation, member.name);
                }
                hpp::optional<script_element_drawer_scope> element_drawers;
                if(drawer == member_drawer::elements)
                {
                    element_drawers.emplace();
                }
                if(drawn)
                {
                    result |= *drawn;
                }
                else if(member.field != nullptr)
                {
                    draw_field(*member.field, presentation, has_rows_above);
                }
                else
                {
                    draw_property(*member.property, presentation, has_rows_above);
                }
            }
            override_ctx.pop_segment();
            ImGui::PopReadonly();
            if(!passes_through)
            {
                draw_member_help_boxes(presentation);
            }
            ImGui::PopID();
            has_rows_above = true;
        }
    }
    else
    {
        // // Object is null, show as read-only field
        var_info field_info;
        field_info.is_property = true;
        field_info.read_only = true;

        std::string null_text = "Unknown (" + type.get_name() + ")";
        entt::meta_any null_var = entt::forward_as_meta(null_text);
        auto null_var_proxy = make_proxy(null_var);
        
        {
            result |= inspect_var(ctx, null_var, null_var_proxy, field_info);
        }
    }

    return result;
}

auto inspector_mono_object_pinned::inspect(rtti::context& ctx,
                                           entt::meta_any& var,
                                           const meta_any_proxy& var_proxy,
                                           const var_info& info,
                                           const entt::meta_custom& custom) -> inspect_result
{
    meta_any_proxy obj_proxy;
    obj_proxy.impl->parent = var_proxy.impl;
    obj_proxy.impl->type_name = entt::get_pretty_name(var.type());
    obj_proxy.impl->name = var_proxy.impl->name;
    obj_proxy.impl->getter = [parent_proxy = var_proxy](entt::meta_any& result) -> bool
    {
        entt::meta_any var;
        if(parent_proxy.impl->getter(var) && var)
        {
            auto pinned_ptr = var.cast<dotnet::object_pinned_ptr>();
            if(!pinned_ptr)
            {
                return false;
            }
            result = entt::meta_any{std::in_place_type<dotnet::object_pinned_ptr>, pinned_ptr};
            return true;
        }
        return false;
    };
    obj_proxy.impl->setter = [parent_proxy = var_proxy](meta_any_proxy& proxy, const entt::meta_any& value, uint64_t execution_count) mutable
    {
        entt::meta_any var;
        if(proxy.impl->getter(var) && var)
        {
            var.assign(value);
            return parent_proxy.impl->setter(parent_proxy, var, execution_count);
        }
        return false;
    };


    auto pinned_ptr = var.cast<dotnet::object_pinned_ptr>();
    if(!pinned_ptr)
    {
        return {};
    }
    auto obj_var = entt::meta_any{std::in_place_type<dotnet::object_pinned_ptr>, pinned_ptr};

    return inspector_mono_object::inspect(ctx, obj_var, obj_proxy, info, custom);
}

/**
 * @brief Inspects a serializable object held by a member, its fields and properties drawn by the main inspector: in a
 * section titled with the member's name, or in a foldout when the member has [Foldable].
 */
auto inspect_serializable_object(rtti::context& ctx,
                                 dotnet::object_pinned_ptr pinned_ptr,
                                 const meta_any_proxy& obj_proxy,
                                 const nested_object_layout& layout,
                                 const var_info& info) -> inspect_result
{
    inspect_result result{};
    auto obj_var = entt::meta_any{std::in_place_type<dotnet::object_pinned_ptr>, pinned_ptr};
    inspector_mono_object inspector;
    if(!layout.is_foldable)
    {
        if(!layout.has_header)
        {
            draw_property_header(layout.label, layout.has_rows_above);
        }
        // The nested members' ids stay apart from those of the members around the object.
        ImGui::PushID(layout.name.c_str());
        result |= inspector.inspect(ctx, obj_var, obj_proxy, info, {});
        ImGui::PopID();
        return result;
    }
    const float header_x = ImGui::GetCursorScreenPos().x;
    // Labelled as the rows are, identified by the member's name.
    if(ImGui::TreeNodeEx(layout.name.c_str(),
                         ImGuiTreeNodeFlags_DefaultOpen,
                         "%s",
                         string_utils::capitalize(layout.label).c_str()))
    {
        ImGui::PushStyleVar(ImGuiStyleVar_IndentSpacing, 8.0f);
        {
            const container_widgets::body_frame body(header_x);
            result |= inspector.inspect(ctx, obj_var, obj_proxy, info, {});
        }
        ImGui::PopStyleVar();
        ImGui::TreePop();
    }
    return result;
}

auto inspector_mono_enum_key::inspect(rtti::context& ctx,
                                      entt::meta_any& var,
                                      const meta_any_proxy& var_proxy,
                                      const var_info& info,
                                      const entt::meta_custom& custom) -> inspect_result
{
    auto& key = var.cast<mono_enum_key&>();
    const auto names = key.type.get_enum_values<std::int64_t>();
    const auto current = std::find_if(names.begin(),
                                      names.end(),
                                      [&](const auto& name)
                                      {
                                          return name.first == key.value;
                                      });
    const std::string preview = current != names.end() ? current->second : std::to_string(key.value);

    inspect_result result{};
    if(info.read_only)
    {
        ImGui::LabelText("##enum_key", "%s", preview.c_str());
        return result;
    }
    if(ImGui::BeginCombo("##enum_key", preview.c_str()))
    {
        for(const auto& [value, name] : names)
        {
            const bool is_selected = value == key.value;
            if(ImGui::Selectable(name.c_str(), is_selected))
            {
                key.value = value;
                result.changed = true;
                result.edit_finished = true;
            }
            if(is_selected)
            {
                ImGui::SetItemDefaultFocus();
            }
        }
        ImGui::EndCombo();
    }
    ImGui::DrawItemActivityOutline();
    return result;
}

} // namespace unravel
