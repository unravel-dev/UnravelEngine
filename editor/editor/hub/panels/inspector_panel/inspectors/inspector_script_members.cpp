#include "inspector_script_members.h"

#include <engine/scripting/ecs/systems/script_system.h>
#include <hpp/string_view.hpp>
#include <logging/logging.h>

#include <algorithm>
#include <cstdlib>

namespace unravel
{
namespace script_members_detail
{
/// The tab-separated fields of one line of a description (ScriptMembers.internal_n2m_describe), each unit separator
/// turned back into the line break it stands for.
auto split_description_fields(hpp::string_view line) -> std::vector<std::string>
{
    std::vector<std::string> fields;
    while(true)
    {
        const size_t tab = line.find('\t');
        std::string field(line.substr(0, tab));
        std::replace(field.begin(), field.end(), '\x1F', '\n');
        fields.push_back(std::move(field));
        if(tab == hpp::string_view::npos)
        {
            return fields;
        }
        line.remove_prefix(tab + 1);
    }
}

auto to_float(const std::string& text) -> float
{
    return std::strtof(text.c_str(), nullptr);
}

auto to_int(const std::string& text) -> int
{
    return static_cast<int>(std::strtol(text.c_str(), nullptr, 10));
}

auto to_message_type(const std::string& name) -> script_member_presentation::message_type
{
    using message_type = script_member_presentation::message_type;
    if(name == "None")
    {
        return message_type::none;
    }
    if(name == "Warning")
    {
        return message_type::warning;
    }
    if(name == "Error")
    {
        return message_type::error;
    }
    return message_type::info;
}

auto to_condition_effect(const std::string& name) -> script_member_presentation::condition_effect
{
    using condition_effect = script_member_presentation::condition_effect;
    if(name == "hide")
    {
        return condition_effect::hide;
    }
    if(name == "enable")
    {
        return condition_effect::enable;
    }
    if(name == "disable")
    {
        return condition_effect::disable;
    }
    return condition_effect::show;
}

/// "1,-2,3" as numbers.
auto to_values(const std::string& text) -> std::vector<std::int64_t>
{
    std::vector<std::int64_t> values;
    size_t start = 0;
    while(start < text.size())
    {
        size_t end = text.find(',', start);
        if(end == std::string::npos)
        {
            end = text.size();
        }
        values.push_back(std::strtoll(text.substr(start, end - start).c_str(), nullptr, 10));
        start = end + 1;
    }
    return values;
}

/// Applies one line of a member's description to @p member.
void apply_description_line(const std::vector<std::string>& fields, script_member_presentation& member)
{
    const auto& key = fields[0];
    const auto count = fields.size();
    if(key == "flags")
    {
        member.is_flags_enum = true;
    }
    else if(key == "hide")
    {
        member.is_hidden = true;
    }
    else if(key == "header" && count == 2)
    {
        member.headers.push_back(fields[1]);
    }
    else if(key == "space" && count == 2)
    {
        member.space += to_float(fields[1]);
    }
    else if(key == "tooltip" && count == 2)
    {
        member.tooltip = fields[1];
    }
    else if(key == "label" && count == 2)
    {
        member.label = fields[1];
    }
    else if(key == "range" && count == 3)
    {
        member.min = to_float(fields[1]);
        member.max = to_float(fields[2]);
    }
    else if(key == "min" && count == 2)
    {
        member.min = to_float(fields[1]);
    }
    else if(key == "max" && count == 2)
    {
        member.max = to_float(fields[1]);
    }
    else if(key == "step" && count == 2)
    {
        member.step = to_float(fields[1]);
    }
    else if(key == "read_only")
    {
        member.is_read_only = true;
    }
    else if(key == "delayed")
    {
        member.is_delayed = true;
    }
    else if(key == "foldable")
    {
        member.is_foldable = true;
    }
    else if(key == "text_area" && count == 3)
    {
        member.text_area_min_lines = std::max(1, to_int(fields[1]));
        member.text_area_max_lines = std::max(member.text_area_min_lines, to_int(fields[2]));
    }
    else if(key == "color_usage" && count == 3)
    {
        member.shows_alpha = fields[1] == "1";
        member.is_hdr = fields[2] == "1";
    }
    else if(key == "help" && count == 3)
    {
        member.help_boxes.push_back({to_message_type(fields[1]), fields[2]});
    }
    else if(key == "condition" && count == 7)
    {
        script_member_presentation::condition condition;
        condition.effect = to_condition_effect(fields[1]);
        condition.member = fields[2];
        condition.is_property = fields[3] == "property";
        condition.value_type = fields[4];
        condition.is_flags = fields[5] == "1";
        condition.values = to_values(fields[6]);
        member.conditions.push_back(std::move(condition));
    }
}

/// Reads a description into @p presentation; returns the warnings it holds.
auto parse_description(hpp::string_view text, script_type_presentation& presentation) -> std::vector<std::string>
{
    std::vector<std::string> warnings;
    script_member_presentation* member = nullptr;
    while(!text.empty())
    {
        const size_t line_end = std::min(text.find('\n'), text.size());
        const auto fields = split_description_fields(text.substr(0, line_end));
        text.remove_prefix(std::min(line_end + 1, text.size()));
        if(fields.empty() || fields[0].empty())
        {
            continue;
        }
        if(fields[0] == "warning" && fields.size() == 2)
        {
            warnings.push_back(fields[1]);
        }
        else if(fields[0] == "member" && fields.size() == 3)
        {
            member = &presentation.members[fields[1]];
            member->order = to_int(fields[2]);
        }
        else if(member != nullptr)
        {
            apply_description_line(fields, *member);
        }
    }
    return warnings;
}

/// The presentations read since the script libraries last loaded, by type handle.
struct presentation_cache
{
    uint64_t libraries_version{};
    dotnet::method_invoker<std::string(dotnet::type)> describe;
    std::unordered_map<const void*, script_type_presentation> types;
};

auto get_presentation_cache() -> presentation_cache&
{
    static presentation_cache cache;
    return cache;
}

/// Reads the member @p name of @p object as a number of type T, widened to 64 bits.
template<typename T>
auto read_member_number(const dotnet::object& object, const std::string& name, bool is_property) -> std::int64_t
{
    if(is_property)
    {
        return static_cast<std::int64_t>(dotnet::make_property_invoker<T>(object.get_type(), name).get_value(object));
    }
    return static_cast<std::int64_t>(dotnet::make_field_invoker<T>(object.get_type(), name).get_value(object));
}

/// The value of the member a condition reads, as a number; nothing when it cannot be read.
auto read_condition_value(const script_member_presentation::condition& condition, const dotnet::object& object)
    -> hpp::optional<std::int64_t>
{
    using reader = std::int64_t (*)(const dotnet::object&, const std::string&, bool);
    // clang-format off
    static const std::unordered_map<std::string, reader> readers = {
        {"Boolean", &read_member_number<bool>},
        {"SByte",   &read_member_number<std::int8_t>},
        {"Byte",    &read_member_number<std::uint8_t>},
        {"Int16",   &read_member_number<std::int16_t>},
        {"UInt16",  &read_member_number<std::uint16_t>},
        {"Int32",   &read_member_number<std::int32_t>},
        {"UInt32",  &read_member_number<std::uint32_t>},
        {"Int64",   &read_member_number<std::int64_t>},
        {"UInt64",  &read_member_number<std::uint64_t>},
    };
    // clang-format on
    const auto found = readers.find(condition.value_type);
    if(found == readers.end())
    {
        return hpp::nullopt;
    }
    try
    {
        return found->second(object, condition.member, condition.is_property);
    }
    catch(const std::exception&)
    {
        return hpp::nullopt;
    }
}

/// Whether @p value meets @p condition: true or not zero without values, else equal to one of them, or for a flags
/// enum holding all the flags of one of them.
auto meets_condition(const script_member_presentation::condition& condition, std::int64_t value) -> bool
{
    if(condition.values.empty())
    {
        return value != 0;
    }
    return std::any_of(condition.values.begin(),
                       condition.values.end(),
                       [&](std::int64_t expected)
                       {
                           if(condition.is_flags && expected != 0)
                           {
                               return (value & expected) == expected;
                           }
                           return value == expected;
                       });
}
} // namespace script_members_detail

auto script_type_presentation::find(const std::string& name) const -> const script_member_presentation&
{
    static const script_member_presentation defaults;
    const auto found = members.find(name);
    return found != members.end() ? found->second : defaults;
}

auto get_script_type_presentation(rtti::context& ctx, const dotnet::type& type) -> const script_type_presentation&
{
    using namespace script_members_detail;
    static const script_type_presentation empty;
    if(!type.valid() || !ctx.has<script_system>())
    {
        return empty;
    }
    auto& scripts = ctx.get_cached<script_system>();
    if(!scripts.is_scripting_loaded())
    {
        return empty;
    }
    auto& cache = get_presentation_cache();
    if(cache.libraries_version != scripts.get_libraries_version())
    {
        cache = {};
        cache.libraries_version = scripts.get_libraries_version();
        try
        {
            const auto members_type = scripts.get_engine_assembly().get_type("Unravel.Core", "ScriptMembers");
            cache.describe = dotnet::make_method_invoker<std::string(dotnet::type)>(
                members_type.get_method("internal_n2m_describe", 1));
        }
        catch(const std::exception& e)
        {
            APPLOG_WARNING("The Inspector cannot read the attributes of script members: {}", e.what());
        }
    }
    const auto* handle = static_cast<const void*>(type.get_internal_ptr());
    const auto cached = cache.types.find(handle);
    if(cached != cache.types.end())
    {
        return cached->second;
    }
    auto& presentation = cache.types[handle];
    if(!cache.describe.valid())
    {
        return presentation;
    }
    try
    {
        for(const auto& warning : parse_description(cache.describe(type), presentation))
        {
            APPLOG_WARNING("{}", warning);
        }
    }
    catch(const std::exception& e)
    {
        APPLOG_WARNING("The Inspector cannot read the attributes of the members of {}: {}", type.get_fullname(), e.what());
    }
    return presentation;
}

auto is_script_flags_enum(const dotnet::type& type) -> bool
{
    const auto attributes = type.get_attributes();
    return std::any_of(attributes.begin(),
                       attributes.end(),
                       [](const dotnet::object& attribute)
                       {
                           return attribute.get_type().get_fullname() == "System.FlagsAttribute";
                       });
}

auto evaluate_script_member_state(const script_member_presentation& member, const dotnet::object& object)
    -> script_member_state
{
    using namespace script_members_detail;
    using condition_effect = script_member_presentation::condition_effect;
    script_member_state state;
    if(member.conditions.empty() || !object.valid())
    {
        return state;
    }
    for(const auto& condition : member.conditions)
    {
        const auto value = read_condition_value(condition, object);
        if(!value)
        {
            continue;
        }
        const bool holds = meets_condition(condition, *value);
        switch(condition.effect)
        {
            case condition_effect::show:
                state.is_shown &= holds;
                break;
            case condition_effect::hide:
                state.is_shown &= !holds;
                break;
            case condition_effect::enable:
                state.is_enabled &= holds;
                break;
            case condition_effect::disable:
                state.is_enabled &= !holds;
                break;
        }
    }
    return state;
}

} // namespace unravel
