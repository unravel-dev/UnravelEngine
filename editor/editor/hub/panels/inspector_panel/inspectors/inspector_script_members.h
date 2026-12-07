#pragma once

#include <context/context.hpp>
#include <dotnetpp/dotnetpp.h>
#include <hpp/optional.hpp>
#include <hpp/string_view.hpp>

#include <algorithm>
#include <cstdint>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace unravel
{

/**
 * @brief How the Inspector shows one field or property of a C# type: what its PropertyAttribute attributes ask for
 * (Attributes.cs), as ScriptMembers.cs describes them. A member without any has the defaults.
 */
struct script_member_presentation
{
    /// What a condition on another member does to the row (ShowIf, HideIf, EnableIf, DisableIf).
    enum class condition_effect
    {
        show,
        hide,
        enable,
        disable,
    };

    /// A condition on another member of the same object.
    struct condition
    {
        condition_effect effect{condition_effect::show};
        /// The member the condition reads.
        std::string member;
        /// Whether that member is a property; else a field.
        bool is_property{};
        /// The type the member is read as: "Boolean", or the integer type of the member or of its enum.
        std::string value_type;
        /// Whether the member is an enum marked [Flags]: a value matches when the member has all its flags.
        bool is_flags{};
        /// The values the member is compared with; empty to test whether it is true or not zero.
        std::vector<std::int64_t> values;
    };

    /// The kind of a help box (MessageType): its icon and color.
    enum class message_type
    {
        none,
        info,
        warning,
        error,
    };

    /// A [HelpBox] under the row.
    struct help_box
    {
        message_type type{message_type::info};
        std::string text;
    };

    /// [Order]: the row's place among the object's rows, lower first.
    int order{};
    /// [Hide]: the member has no row.
    bool is_hidden{};
    /// The member holds an enum marked [Flags]: its row sets each flag with a check box.
    bool is_flags_enum{};
    /// [Header] titles above the row, in order.
    std::vector<std::string> headers;
    /// [Space]: the gap above the row, in pixels at a display scale of 100%.
    float space{};
    /// [Tooltip]: empty for none.
    std::string tooltip;
    /// [Label]: the row's label; empty for the member's name.
    std::string label;
    /// [Range], [Min], [Max], [Step].
    hpp::optional<float> min;
    hpp::optional<float> max;
    hpp::optional<float> step;
    /// [ReadOnly]: shown, not editable.
    bool is_read_only{};
    /// [Delayed]: an edit is written when it ends.
    bool is_delayed{};
    /// [Foldable]: a nested object folds out.
    bool is_foldable{};
    /// [TextArea]: the lines a string's box shows at least and grows to; 0 for a single line.
    int text_area_min_lines{};
    int text_area_max_lines{};
    /// [ColorUsage]: whether a color's row shows its alpha, and whether its channels go above 1.
    bool shows_alpha{true};
    bool is_hdr{};
    /// [HelpBox] boxes under the row, in order.
    std::vector<help_box> help_boxes;
    /// [ShowIf], [HideIf], [EnableIf], [DisableIf].
    std::vector<condition> conditions;

    /// The row's label: [Label]'s text, or @p member_name.
    auto get_label(const std::string& member_name) const -> const std::string&
    {
        return label.empty() ? member_name : label;
    }
};

/// What the conditions of a member make of its row on one object.
struct script_member_state
{
    /// The row shows: its [ShowIf] conditions hold and its [HideIf] ones do not.
    bool is_shown{true};
    /// The row can be edited: its [EnableIf] conditions hold and its [DisableIf] ones do not.
    bool is_enabled{true};
};

/// How the Inspector shows the members of one C# type.
struct script_type_presentation
{
    /// By member name; a member without presentation attributes is not listed.
    std::unordered_map<std::string, script_member_presentation> members;

    /// The presentation of the member @p name: the defaults when it has no presentation attributes.
    auto find(const std::string& name) const -> const script_member_presentation&;
};

/**
 * @brief The presentation of the members of @p type and its base types, read from the type's attributes on the first
 * call after the script libraries load and kept while they stay loaded. The first read logs once each attribute the
 * editor cannot follow (a condition naming no member). Empty while scripting is not loaded. Main thread.
 */
auto get_script_type_presentation(rtti::context& ctx, const dotnet::type& type) -> const script_type_presentation&;

/**
 * @brief Evaluates the conditions of @p member on @p object, reading the members they name as the row reads its own
 * value: no method of the script is called beyond a property's getter. A condition whose member cannot be read is
 * skipped: it neither hides the row nor makes it read only.
 */
auto evaluate_script_member_state(const script_member_presentation& member, const dotnet::object& object)
    -> script_member_state;

/// Whether the C# enum @p type is marked [Flags]: its values combine.
auto is_script_flags_enum(const dotnet::type& type) -> bool;

/// The value of a C# enum, read as its underlying type @p T, as the bits flags are tested with.
template<typename T>
auto script_enum_to_bits(T value) -> std::uint64_t
{
    return static_cast<std::uint64_t>(static_cast<std::make_unsigned_t<T>>(value));
}

/// The value of a C# enum of underlying type @p T that holds @p bits.
template<typename T>
auto script_enum_from_bits(std::uint64_t bits) -> T
{
    return static_cast<T>(static_cast<std::make_unsigned_t<T>>(bits));
}

/**
 * @brief How a combination of flags is spelled, as C# spells it: the names of the single flags (named values of one
 * bit) @p value holds, in declaration order, joined with ", " ("Ground, Water"). The Inspector shows it and the MCP
 * tools read and write it. Empty when @p value is 0 or holds a bit no single flag names.
 */
template<typename T>
auto get_script_flags_text(const std::vector<std::pair<T, std::string>>& names, T value) -> std::string
{
    const auto bits = script_enum_to_bits(value);
    std::uint64_t covered = 0;
    std::string text;
    for(const auto& [entry_value, entry_name] : names)
    {
        const auto entry_bits = script_enum_to_bits(entry_value);
        const bool is_single_flag = entry_bits != 0 && (entry_bits & (entry_bits - 1)) == 0;
        if(is_single_flag && (bits & entry_bits) == entry_bits && (covered & entry_bits) == 0)
        {
            text += text.empty() ? entry_name : ", " + entry_name;
            covered |= entry_bits;
        }
    }
    return bits != 0 && covered == bits ? text : std::string{};
}

/**
 * @brief The value a combination of flags spells, as get_script_flags_text gives it: each part between commas, the
 * spaces around it ignored, is one of @p names. False, and @p value unchanged, when a part names none of them.
 */
template<typename T>
auto parse_script_flags_text(const std::vector<std::pair<T, std::string>>& names, hpp::string_view text, T& value)
    -> bool
{
    std::uint64_t bits = 0;
    std::size_t start = 0;
    while(start <= text.size())
    {
        auto end = text.find(',', start);
        if(end == hpp::string_view::npos)
        {
            end = text.size();
        }
        auto part = text.substr(start, end - start);
        while(!part.empty() && part.front() == ' ')
        {
            part = part.substr(1);
        }
        while(!part.empty() && part.back() == ' ')
        {
            part = part.substr(0, part.size() - 1);
        }
        const auto found = std::find_if(names.begin(),
                                        names.end(),
                                        [&](const std::pair<T, std::string>& entry)
                                        {
                                            return hpp::string_view(entry.second) == part;
                                        });
        if(part.empty() || found == names.end())
        {
            return false;
        }
        bits |= script_enum_to_bits(found->first);
        start = end + 1;
    }
    value = script_enum_from_bits<T>(bits);
    return true;
}

} // namespace unravel
