#include "multi_edit.h"
#include "inspectors.h"

#include <editor/editing/actions/composite_action.h>
#include <editor/editing/actions/entity_actions.h>
#include <editor/editing/editing_manager.h>
#include <engine/meta/ecs/components/script_component.hpp>

#include <serialization/document_paths.h>
#include <serialization/sparse_document.h>
#include <string_utils/utils.h>

#include <imgui/imgui.h>
#include <ser20/external/simdjson/simdjson.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <map>
#include <set>
#include <utility>

namespace unravel
{
namespace
{

/// The node a component's saved document holds it under.
constexpr const char* MULTI_EDIT_COMPONENT_ROOT = "component";
/// How often the marks of differing rows are worked out again while nothing is edited, in seconds.
constexpr double MULTI_EDIT_MIXED_REFRESH_SECONDS = 0.5;
/// How long a frame may spend on the marks of one component or script, in seconds: a large selection is compared over
/// several frames.
constexpr double MULTI_EDIT_MIXED_FRAME_SECONDS = 0.001;

/// What the rows drawn now edit: a native component of every selected entity, or one script of the drawn entity and
/// the one that stands for it on each other.
struct edited_part
{
    /// The component's type, a script's component for a script; empty while the rows edit the drawn entity alone.
    entt::meta_type type{};
    /// The drawn entity's script; nil for a native component.
    hpp::uuid script_slot{};
    script_identity script{};
    /// What the paths of the drawn script's rows start with; empty for a native component.
    std::string path{};

    auto is_script() const -> bool
    {
        return !script_slot.is_nil();
    }

    /// The node a saved state of the part holds it under.
    auto get_root() const -> const char*
    {
        return is_script() ? SCRIPT_OBJECT_KEY : MULTI_EDIT_COMPONENT_ROOT;
    }
};

/// The edited part as one of the selected entities has it.
struct part_target
{
    entt::handle entity{};
    /// The entity's own script; nil for a native component.
    hpp::uuid script_slot{};
};

/// The differing rows of one component or script.
struct mixed_rows
{
    /// What differs, as the last whole comparison found it.
    serialization::path_set paths;
    /// When that comparison ended; 0 asks for a new one.
    double time{};
    /// The comparison under way: what the first @c compared of the other entities differ in.
    serialization::path_set found;
    size_t compared{};
    /// The frame it was last taken further in.
    int frame{-1};
    /// The frame an edit last changed the rows in: while a drag edits them every frame, no comparison would end.
    int edited_frame{-1};
};

/// A component's type, and the drawn entity's script for a script.
using mixed_rows_key = std::pair<entt::id_type, hpp::uuid>;

struct multi_edit_state
{
    bool is_active{};
    entt::handle shown{};
    std::vector<entt::handle> others;
    edited_part part{};
    /// The row an edit carries besides the edited one, within the part; empty for none.
    std::string carried_row{};
    std::map<mixed_rows_key, mixed_rows> mixed;
    std::vector<multi_edit::asset_identity> other_assets;
    /// The frame a drag field changed its value in: an edit made then moves each entity by the same amounts, kept in
    /// the field's range.
    int drag_frame{-1};
    double drag_min{};
    double drag_max{};
};

auto get_state() -> multi_edit_state&
{
    static multi_edit_state state;
    return state;
}

auto get_seconds() -> double
{
    using clock = std::chrono::steady_clock;
    return std::chrono::duration<double>(clock::now().time_since_epoch()).count();
}

/// The paths of @p changed that lie in the row at @p row_path or hold it: what an edit of the row changed, without
/// what the component's setters changed beside it. All of @p changed when none does or the row has no path.
auto keep_row_paths(const serialization::path_set& changed, const std::string& row_path) -> serialization::path_set
{
    if(row_path.empty())
    {
        return changed;
    }
    serialization::path_set kept;
    for(const auto& path : changed)
    {
        if(serialization::is_path_within(path, row_path) || serialization::is_path_within(row_path, path))
        {
            kept.insert(path);
        }
    }
    return kept.empty() ? changed : kept;
}

/// @p key under @p path, as a row path names it.
auto join_mixed_path(const std::string& path, std::string_view key) -> std::string
{
    return path.empty() ? std::string(key) : path + "/" + std::string(key);
}

/// Element @p index of the array at @p path, as a row path names it: "materials[0]".
auto join_mixed_element(const std::string& path, size_t index) -> std::string
{
    return path + "[" + std::to_string(index) + "]";
}

/// The elements of a script's saved list, which holds them beside their type and number.
auto get_script_list_elements(simdjson::dom::element value, simdjson::dom::array& elements) -> bool
{
    simdjson::dom::object list;
    return value.get(list) == simdjson::SUCCESS && list.size() == 3 &&
           list[SCRIPT_LIST_TYPE_KEY].error() == simdjson::SUCCESS &&
           list[SCRIPT_LIST_SIZE_KEY].error() == simdjson::SUCCESS &&
           list[SCRIPT_LIST_ELEMENTS_KEY].get(elements) == simdjson::SUCCESS;
}

/// The elements of a saved list: an array, or a script's list.
auto get_list_elements(simdjson::dom::element value, simdjson::dom::array& elements) -> bool
{
    return value.get(elements) == simdjson::SUCCESS || get_script_list_elements(value, elements);
}

/// Whether @p value is a script's saved dictionary. Its row edits it whole, so it is one value here: an entry has no
/// place of its own to be compared or loaded by. A script's own class that holds two lists of these names and nothing
/// else is saved the same way, so it is one value too.
auto is_saved_dictionary(simdjson::dom::element value) -> bool
{
    simdjson::dom::object lists;
    simdjson::dom::element keys;
    simdjson::dom::element values;
    simdjson::dom::array elements;
    return value.get(lists) == simdjson::SUCCESS && lists.size() == 2 &&
           lists[SCRIPT_DICTIONARY_KEYS_KEY].get(keys) == simdjson::SUCCESS &&
           lists[SCRIPT_DICTIONARY_VALUES_KEY].get(values) == simdjson::SUCCESS &&
           get_script_list_elements(keys, elements) && get_script_list_elements(values, elements);
}

/// The members of a saved object, which a script's list or dictionary is not.
auto get_object_members(simdjson::dom::element value, simdjson::dom::object& members) -> bool
{
    simdjson::dom::array elements;
    return value.get(members) == simdjson::SUCCESS && !get_script_list_elements(value, elements) &&
           !is_saved_dictionary(value);
}

/// Every value under @p value, by path: what differs when only one of the entities has it.
void collect_mixed_value_paths(simdjson::dom::element value, const std::string& path, serialization::path_set& out)
{
    simdjson::dom::object object;
    if(get_object_members(value, object) && object.size() > 0)
    {
        for(const auto field : object)
        {
            collect_mixed_value_paths(field.value, join_mixed_path(path, field.key), out);
        }
        return;
    }
    simdjson::dom::array array;
    if(get_list_elements(value, array) && array.size() > 0)
    {
        size_t index = 0;
        for(const auto element : array)
        {
            collect_mixed_value_paths(element, join_mixed_element(path, index++), out);
        }
        return;
    }
    out.insert(path);
}

void collect_differing_paths(simdjson::dom::element lhs, simdjson::dom::element rhs, const std::string& path, serialization::path_set& out);

void collect_differing_members(simdjson::dom::object lhs, simdjson::dom::object rhs, const std::string& path, serialization::path_set& out)
{
    for(const auto field : lhs)
    {
        const auto child = join_mixed_path(path, field.key);
        simdjson::dom::element other;
        if(rhs[field.key].get(other) == simdjson::SUCCESS)
        {
            collect_differing_paths(field.value, other, child, out);
        }
        else
        {
            collect_mixed_value_paths(field.value, child, out);
        }
    }
    for(const auto field : rhs)
    {
        simdjson::dom::element other;
        if(lhs[field.key].get(other) != simdjson::SUCCESS)
        {
            collect_mixed_value_paths(field.value, join_mixed_path(path, field.key), out);
        }
    }
}

void collect_differing_elements(simdjson::dom::array lhs, simdjson::dom::array rhs, const std::string& path, serialization::path_set& out)
{
    auto lhs_it = lhs.begin();
    auto rhs_it = rhs.begin();
    for(size_t index = 0; lhs_it != lhs.end() || rhs_it != rhs.end(); ++index)
    {
        const auto child = join_mixed_element(path, index);
        if(lhs_it != lhs.end() && rhs_it != rhs.end())
        {
            collect_differing_paths(*lhs_it, *rhs_it, child, out);
        }
        else
        {
            collect_mixed_value_paths(lhs_it != lhs.end() ? *lhs_it : *rhs_it, child, out);
        }
        if(lhs_it != lhs.end())
        {
            ++lhs_it;
        }
        if(rhs_it != rhs.end())
        {
            ++rhs_it;
        }
    }
}

/// The paths where @p lhs and @p rhs differ. Arrays are compared element by element, so an element that differs (a
/// material slot, an entry of a list) marks its own rows, not every row of the array.
void collect_differing_paths(simdjson::dom::element lhs, simdjson::dom::element rhs, const std::string& path, serialization::path_set& out)
{
    simdjson::dom::object lhs_object;
    simdjson::dom::object rhs_object;
    if(get_object_members(lhs, lhs_object) && get_object_members(rhs, rhs_object))
    {
        collect_differing_members(lhs_object, rhs_object, path, out);
        return;
    }
    simdjson::dom::array lhs_array;
    simdjson::dom::array rhs_array;
    if(get_list_elements(lhs, lhs_array) && get_list_elements(rhs, rhs_array))
    {
        collect_differing_elements(lhs_array, rhs_array, path, out);
        return;
    }
    if(simdjson::minify(lhs) != simdjson::minify(rhs))
    {
        out.insert(path);
    }
}

/// The node a saved state holds its object under, @p root, parsed by @p parser.
auto parse_root_node(simdjson::dom::parser& parser,
                     const std::string& state,
                     const std::string& root,
                     simdjson::dom::element& out) -> bool
{
    simdjson::dom::element document;
    return parser.parse(state).get(document) == simdjson::SUCCESS && document[root].get(out) == simdjson::SUCCESS;
}

/// The paths where two saved states of an object differ, held under @p root, element by element in arrays: what an
/// edit changed.
auto find_changed_paths(const std::string& before, const std::string& after, const std::string& root)
    -> serialization::path_set
{
    serialization::path_set changed;
    simdjson::dom::parser before_parser;
    simdjson::dom::parser after_parser;
    simdjson::dom::element before_node;
    simdjson::dom::element after_node;
    if(parse_root_node(before_parser, before, root, before_node) &&
       parse_root_node(after_parser, after, root, after_node))
    {
        collect_differing_paths(before_node, after_node, {}, changed);
    }
    return changed;
}

/// The value at @p path ("light/intensity", "materials[0]/roughness") under @p node; false when there is none.
auto find_value_at_path(simdjson::dom::element node, const std::string& path, simdjson::dom::element& out) -> bool
{
    out = node;
    size_t position = 0;
    while(position < path.size())
    {
        if(path[position] == '/')
        {
            ++position;
            continue;
        }
        if(path[position] == '[')
        {
            const auto close = path.find(']', position);
            simdjson::dom::array array;
            if(close == std::string::npos || !get_list_elements(out, array))
            {
                return false;
            }
            const auto index = static_cast<size_t>(std::strtoull(path.c_str() + position + 1, nullptr, 10));
            if(array.at(index).get(out) != simdjson::SUCCESS)
            {
                return false;
            }
            position = close + 1;
            continue;
        }
        const auto end = std::min(path.find_first_of("/[", position), path.size());
        simdjson::dom::object object;
        if(out.get(object) != simdjson::SUCCESS ||
           object[std::string_view(path).substr(position, end - position)].get(out) != simdjson::SUCCESS)
        {
            return false;
        }
        position = end;
    }
    return true;
}

/// The number at @p path under @p node; none when it holds none.
auto read_number_at_path(simdjson::dom::element node, const std::string& path) -> hpp::optional<double>
{
    simdjson::dom::element value;
    double number = 0.0;
    if(!find_value_at_path(node, path, value) || !value.is_number() || value.get_double().get(number) != simdjson::SUCCESS)
    {
        return hpp::nullopt;
    }
    return number;
}

/// The number of elements of the list at @p path under @p node; 0 when there is none.
auto read_array_size_at_path(simdjson::dom::element node, const std::string& path) -> size_t
{
    simdjson::dom::element value;
    simdjson::dom::array array;
    return find_value_at_path(node, path, value) && get_list_elements(value, array) ? array.size() : 0;
}

/**
 * @brief The array @p array_path is paired with (PAIRED_PROPERTY_ATTRIBUTE): the sibling whose element i it holds for,
 *        as a model's material instances hold for its shared materials. Its own saved list may stop early (instances
 *        without overrides), so its length is the sibling's. Empty for an array no property pairs.
 */
auto find_pairing_array(const entt::meta_type& component_type, const std::string& array_path) -> std::string
{
    const auto split = array_path.rfind('/');
    const std::string parent = split == std::string::npos ? std::string{} : array_path.substr(0, split);
    const std::string name = split == std::string::npos ? array_path : array_path.substr(split + 1);
    if(parent.find('[') != std::string::npos)
    {
        return {};
    }
    auto type = component_type;
    for(size_t position = 0; type && position < parent.size();)
    {
        const auto end = std::min(parent.find('/', position), parent.size());
        const auto data = type.data(entt::hashed_string{parent.substr(position, end - position).c_str()}.value());
        type = data ? data.type() : entt::meta_type{};
        position = end + 1;
    }
    if(!type)
    {
        return {};
    }
    for(auto [id, data] : type.data())
    {
        if(entt::get_attribute_as<std::string>(data, PAIRED_PROPERTY_ATTRIBUTE) == name)
        {
            return join_mixed_path(parent, entt::get_name(data));
        }
    }
    return {};
}

/**
 * @brief The documents an edit of the drawn entity is loaded into the others from, one per target. The states hold
 * their object under one root: a component's, or an asset's (multi_edit::asset_edit).
 *
 * Each is the drawn entity's state after the edit, written for one target: a list keeps the target's own length,
 * and one shorter than the edited element grows to it, taking the drawn entity's elements it gains whole; the
 * elements the edit does not reach are not loaded. An edit that adds or removes elements gives every target the drawn
 * entity's list. A paired list (a model's material instances) is written at the drawn entity's saved length: a slot
 * past it has no overrides there, and its owner reverts the listed ones. After a drag, each changed number is the
 * target's own moved by the amount the drag moved the drawn entity's, as the gizmo moves them, and kept in the
 * field's range; otherwise every target takes the drawn entity's value.
 */
class edit_carrier
{
public:
    /// What one target loads: a state, and the paths of it to load.
    struct target_load
    {
        std::string state;
        serialization::path_set paths;
    };

    /// The range a drag keeps each target's moved numbers in.
    struct drag_range
    {
        double min{};
        double max{};
    };

    edit_carrier(const entt::meta_type& component_type,
                 std::string root,
                 const std::string& before,
                 const std::string& after,
                 const serialization::path_set& changed,
                 hpp::optional<drag_range> drag)
        : type_(component_type)
        , root_(std::move(root))
        , changed_(changed)
        , after_state_(after)
        , drag_(drag)
    {
        has_after_ = parse_root_node(after_parser_, after, root_, after_node_);
        simdjson::dom::parser before_parser;
        simdjson::dom::element before_node;
        if(!has_after_ || !parse_root_node(before_parser, before, root_, before_node))
        {
            return;
        }
        find_resized_lists(before_node);
        if(!drag_)
        {
            return;
        }
        for(const auto& path : changed)
        {
            const auto from = read_number_at_path(before_node, path);
            const auto to = read_number_at_path(after_node_, path);
            if(from && to)
            {
                offsets_.emplace(path, *to - *from);
            }
        }
    }

    auto make_load(const std::string& target_before) -> target_load
    {
        simdjson::dom::element target_node;
        if(!has_after_ || !parse_root_node(target_parser_, target_before, root_, target_node))
        {
            return {after_state_, changed_};
        }
        target_load load;
        std::map<std::string, size_t> lengths;
        for(const auto& path : changed_)
        {
            add_target_path(target_node, path, load.paths, lengths);
        }
        std::map<std::string, double> numbers;
        for(const auto& [path, offset] : offsets_)
        {
            const auto own = read_number_at_path(target_node, path);
            numbers.emplace(path,
                            own ? std::clamp(*own + offset, drag_->min, drag_->max)
                                : read_number_at_path(after_node_, path).value_or(0.0));
        }
        load.state = fmt::format("{{\"{}\":", root_);
        write_node(after_node_, {}, {numbers, lengths, target_node}, load.state);
        load.state += "}";
        return load;
    }

private:
    /// What write_node writes in place of the drawn entity's values.
    struct target_values
    {
        const std::map<std::string, double>& numbers;
        const std::map<std::string, size_t>& lengths;
        simdjson::dom::element target;
    };

    /// Notes the lists the edit added elements to or removed elements from. A paired list is left out: its saved
    /// length follows its overrides, not its elements.
    void find_resized_lists(simdjson::dom::element before_node)
    {
        for(const auto& path : changed_)
        {
            for(size_t open = path.find('['); open != std::string::npos; open = path.find('[', open + 1))
            {
                const std::string array_path = path.substr(0, open);
                const bool is_resized =
                    read_array_size_at_path(before_node, array_path) != read_array_size_at_path(after_node_, array_path);
                if(is_resized && find_pairing_array(type_, array_path).empty())
                {
                    resized_lists_.insert(array_path);
                }
            }
        }
    }

    /// Adds what the target loads of the changed @p path, and the length each list on the way takes: the target's own,
    /// or up to the edited element. An element the target lacks is loaded whole, with the ones before it it lacks; a
    /// list the edit resized is loaded whole.
    void add_target_path(simdjson::dom::element target_node,
                         const std::string& path,
                         serialization::path_set& paths,
                         std::map<std::string, size_t>& lengths) const
    {
        for(size_t open = path.find('['); open != std::string::npos; open = path.find('[', open + 1))
        {
            const auto close = path.find(']', open);
            if(close == std::string::npos)
            {
                break;
            }
            const std::string array_path = path.substr(0, open);
            if(resized_lists_.count(array_path) > 0)
            {
                paths.insert(array_path);
                return;
            }
            const auto index = static_cast<size_t>(std::strtoull(path.c_str() + open + 1, nullptr, 10));
            const auto own_count = read_array_size_at_path(target_node, array_path);
            const auto pairing = find_pairing_array(type_, array_path);
            const auto count = pairing.empty() ? own_count : read_array_size_at_path(target_node, pairing);
            if(pairing.empty())
            {
                auto& length = lengths.try_emplace(array_path, own_count).first->second;
                length = std::max(length, index + 1);
            }
            else
            {
                lengths.emplace(array_path, read_array_size_at_path(after_node_, array_path));
            }
            if(index >= count)
            {
                for(size_t added = count; added <= index; ++added)
                {
                    paths.insert(join_mixed_element(array_path, added));
                }
                return;
            }
        }
        paths.insert(path);
    }

    /// @p node as JSON, with the target's numbers and list lengths in place of the drawn entity's.
    static void write_node(simdjson::dom::element node, const std::string& path, const target_values& values, std::string& out)
    {
        if(const auto found = values.numbers.find(path); found != values.numbers.end())
        {
            const bool is_integer = node.is_int64() || node.is_uint64();
            out += is_integer ? fmt::format("{}", static_cast<int64_t>(std::llround(found->second)))
                              : fmt::format("{}", found->second);
            return;
        }
        simdjson::dom::array array;
        if(get_list_elements(node, array))
        {
            write_list(node, array, path, values, out);
            return;
        }
        simdjson::dom::object object;
        if(node.get(object) == simdjson::SUCCESS)
        {
            out += '{';
            bool is_first = true;
            for(const auto field : object)
            {
                out += is_first ? "" : ",";
                out += fmt::format("\"{}\":", string_utils::escape_json(std::string(field.key)));
                write_node(field.value, join_mixed_path(path, field.key), values, out);
                is_first = false;
            }
            out += '}';
            return;
        }
        out += simdjson::minify(node);
    }

    /// The list @p node of the drawn entity's state with its @p elements. A list on the way to an edit takes the
    /// target's length: past the drawn entity's elements it holds the target's own, which the load steps over.
    static void write_list(simdjson::dom::element node,
                           simdjson::dom::array elements,
                           const std::string& path,
                           const target_values& values,
                           std::string& out)
    {
        const auto found = values.lengths.find(path);
        if(found == values.lengths.end())
        {
            out += simdjson::minify(node);
            return;
        }
        const size_t length = found->second;
        const bool is_script_list = !node.is_array();
        if(is_script_list)
        {
            out += fmt::format("{{\"{}\":{},\"{}\":{},\"{}\":",
                               SCRIPT_LIST_TYPE_KEY,
                               simdjson::minify(node[SCRIPT_LIST_TYPE_KEY].value()),
                               SCRIPT_LIST_SIZE_KEY,
                               length,
                               SCRIPT_LIST_ELEMENTS_KEY);
        }
        out += '[';
        size_t index = 0;
        for(const auto element : elements)
        {
            if(index == length)
            {
                break;
            }
            out += index == 0 ? "" : ",";
            write_node(element, join_mixed_element(path, index++), values, out);
        }
        for(; index < length; ++index)
        {
            simdjson::dom::element own;
            out += index == 0 ? "" : ",";
            out += find_value_at_path(values.target, join_mixed_element(path, index), own) ? simdjson::minify(own) : "null";
        }
        out += is_script_list ? "]}" : "]";
    }

    entt::meta_type type_;
    std::string root_;
    serialization::path_set changed_;
    std::string after_state_;
    simdjson::dom::parser after_parser_;
    simdjson::dom::parser target_parser_;
    simdjson::dom::element after_node_;
    bool has_after_{};
    std::map<std::string, double> offsets_;
    hpp::optional<drag_range> drag_;
    /// The lists the edit added elements to or removed elements from.
    std::set<std::string> resized_lists_;
};

/// The edited part of @p entity; none when it has none.
auto find_part_target(const edited_part& part, entt::handle entity) -> hpp::optional<part_target>
{
    if(!part.is_script())
    {
        return has_component(entity, part.type) ? hpp::optional<part_target>(part_target{entity}) : hpp::nullopt;
    }
    const auto script = find_script(entity, part.script);
    return script.pinned ? hpp::optional<part_target>(part_target{entity, script.slot}) : hpp::nullopt;
}

/// The edited part of every selected entity that has it, the drawn one's first.
auto find_part_targets(const multi_edit_state& state) -> std::vector<part_target>
{
    std::vector<part_target> targets{{state.shown, state.part.script_slot}};
    targets.reserve(state.others.size() + 1);
    for(const auto& other : state.others)
    {
        if(const auto target = find_part_target(state.part, other))
        {
            targets.push_back(*target);
        }
    }
    return targets;
}

/// Whether every other entity of the selection drawn has @p part. Asked while one is drawn (multi_edit_state::is_active):
/// the others of an earlier selection stay in the state for comparison only.
auto all_others_have(const multi_edit_state& state, const edited_part& part) -> bool
{
    return std::all_of(state.others.begin(),
                       state.others.end(),
                       [&](const entt::handle& other)
                       {
                           return find_part_target(part, other).has_value();
                       });
}

/// The script of @p shown in @p slot as the edited part.
auto make_script_part(entt::handle shown, const hpp::uuid& slot) -> edited_part
{
    edited_part part{entt::resolve<script_component>(), slot, identify_script(shown, slot)};
    part.path = get_script_path(slot, part.script.type_name);
    return part;
}

/// Loads @p paths of @p saved, a state of the part, into the target's in place; the rest of it stays.
void load_part_paths(const edited_part& part, const part_target& target, const edit_carrier::target_load& saved)
{
    const serialization::scoped_path_filter filter(part.get_root(), saved.paths);
    load_edited_state(target.entity, part.type, target.script_slot, saved.state);
}

/// What the paths of the part's rows start with on @p target; empty for a native component.
auto get_part_path(const edited_part& part, const part_target& target) -> std::string
{
    return part.is_script() ? get_script_path(target.script_slot, part.script.type_name) : std::string{};
}

/// The same as the changes list names it: a script by its place among the entity's.
auto get_pretty_part_path(const edited_part& part, const part_target& target) -> std::string
{
    const auto* scripts = part.is_script() ? target.entity.try_get<script_component>() : nullptr;
    return scripts != nullptr
               ? get_pretty_script_path(find_script_index(*scripts, target.script_slot), part.script.type_name)
               : std::string{};
}

/// The path within the part of the row at @p row_path, which starts with @p part_path; empty for another part's row.
auto strip_part_path(const std::string& row_path, const std::string& part_path) -> std::string
{
    if(part_path.empty())
    {
        return row_path;
    }
    const bool is_in_part = row_path.size() > part_path.size() && serialization::is_path_within(row_path, part_path);
    return is_in_part ? row_path.substr(part_path.size() + 1) : std::string{};
}

/// The undo step of one target's edit, made after it: @p state_before is the target's state before. It records the
/// override at the row the drawn entity's edit was made at, named by the target's own script.
auto make_part_step(const edited_part& part,
                    const part_target& target,
                    const std::string& state_before,
                    const std::string& path_in_part,
                    const std::string& pretty_path_in_part) -> std::shared_ptr<entity_component_state_action_t>
{
    return std::make_shared<entity_component_state_action_t>(
        target.entity,
        part.type,
        target.script_slot,
        state_before,
        join_mixed_path(get_part_path(part, target), path_in_part),
        join_mixed_path(get_pretty_part_path(part, target), pretty_path_in_part));
}

/// Compares the edited part of the drawn entity with the next of the others, for as long as a frame may, and takes
/// over what differs once all were compared.
void compare_next_entities(const multi_edit_state& state, mixed_rows& rows)
{
    const auto& part = state.part;
    const double end_time = get_seconds() + MULTI_EDIT_MIXED_FRAME_SECONDS;
    const auto shown_state = save_edited_state(state.shown, part.type, part.script_slot);
    simdjson::dom::parser shown_parser;
    simdjson::dom::element shown_node;
    const bool has_shown = !shown_state.empty() && parse_root_node(shown_parser, shown_state, part.get_root(), shown_node);
    simdjson::dom::parser other_parser;
    do
    {
        const auto target = find_part_target(part, state.others[rows.compared]);
        const auto other_state =
            has_shown && target ? save_edited_state(target->entity, part.type, target->script_slot) : std::string{};
        simdjson::dom::element other_node;
        if(!other_state.empty() && other_state != shown_state &&
           parse_root_node(other_parser, other_state, part.get_root(), other_node))
        {
            collect_differing_paths(shown_node, other_node, {}, rows.found);
        }
        ++rows.compared;
    } while(rows.compared < state.others.size() && get_seconds() < end_time);

    if(rows.compared == state.others.size())
    {
        rows.paths = std::exchange(rows.found, {});
        rows.compared = 0;
        rows.time = get_seconds();
    }
}

/// Starts the comparison of @p rows over, after an edit, once a frame passes without one. The marks there are stay
/// until it is done.
void restart_comparison(mixed_rows& rows)
{
    rows.found.clear();
    rows.compared = 0;
    rows.time = 0.0;
    rows.edited_frame = ImGui::GetFrameCount();
}

/// Whether the comparison of @p rows goes on or starts in this frame.
auto is_comparison_due(const mixed_rows& rows) -> bool
{
    const int frame = ImGui::GetFrameCount();
    if(rows.frame == frame || rows.edited_frame >= frame - 1)
    {
        return false;
    }
    return rows.compared > 0 || rows.time == 0.0 || get_seconds() - rows.time > MULTI_EDIT_MIXED_REFRESH_SECONDS;
}

} // namespace

namespace multi_edit
{

void begin(entt::handle shown, std::vector<entt::handle> others)
{
    auto& state = get_state();
    const bool is_same = state.shown == shown && state.others == others;
    state.is_active = !others.empty();
    state.shown = shown;
    state.others = std::move(others);
    state.part = {};
    if(!is_same)
    {
        state.mixed.clear();
    }
}

void end()
{
    auto& state = get_state();
    state.is_active = false;
    state.part = {};
}

auto is_active() -> bool
{
    return get_state().is_active;
}

auto get_targets(entt::handle shown) -> std::vector<entt::handle>
{
    const auto& state = get_state();
    std::vector<entt::handle> targets{shown};
    if(state.is_active && shown == state.shown)
    {
        targets.insert(targets.end(), state.others.begin(), state.others.end());
    }
    return targets;
}

auto get_count() -> size_t
{
    const auto& state = get_state();
    return state.is_active ? state.others.size() + 1 : 1;
}

auto all_have(const entt::meta_type& type) -> bool
{
    const auto& state = get_state();
    return !state.is_active || all_others_have(state, {type});
}

auto all_have_script(const hpp::uuid& slot) -> bool
{
    const auto& state = get_state();
    return !state.is_active || all_others_have(state, make_script_part(state.shown, slot));
}

edit_scope::edit_scope(const entt::meta_type& type)
{
    get_state().part = {type};
}

edit_scope::edit_scope(const hpp::uuid& script_slot)
{
    // One entity's edits are not carried: its script needs no identity.
    if(auto& state = get_state(); state.is_active)
    {
        state.part = make_script_part(state.shown, script_slot);
    }
}

edit_scope::~edit_scope()
{
    get_state().part = {};
}

carried_row_scope::carried_row_scope(const std::string& row_path)
{
    auto& state = get_state();
    outer_ = std::exchange(state.carried_row, strip_part_path(row_path, state.part.path));
}

carried_row_scope::~carried_row_scope()
{
    get_state().carried_row = std::move(outer_);
}

auto covers_edit() -> bool
{
    const auto& state = get_state();
    return state.is_active && static_cast<bool>(state.part.type);
}

void record_edit(rtti::context& ctx,
                 const std::string& step_name,
                 const std::string& row_path,
                 const std::string& pretty_row_path,
                 const std::function<void()>& write)
{
    auto& state = get_state();
    const auto& part = state.part;
    const auto targets = find_part_targets(state);
    std::vector<std::string> states_before;
    states_before.reserve(targets.size());
    for(const auto& target : targets)
    {
        states_before.push_back(save_edited_state(target.entity, part.type, target.script_slot));
    }
    const auto path_in_part = strip_part_path(row_path, part.path);
    // An edit of two rows records what changed on each entity; an edit of one, the row.
    const bool carries_row = !state.carried_row.empty();
    const auto step_path = carries_row ? std::string{} : path_in_part;
    const auto pretty_step_path =
        carries_row ? std::string{} : strip_part_path(pretty_row_path, get_pretty_part_path(part, targets.front()));

    write();
    const auto shown_after = save_edited_state(state.shown, part.type, part.script_slot);
    auto changed =
        keep_row_paths(find_changed_paths(states_before.front(), shown_after, part.get_root()), path_in_part);
    if(carries_row && !changed.empty())
    {
        changed.insert(state.carried_row);
    }
    // A drag moves every entity by the same amounts; a typed or picked value is given to all of them.
    hpp::optional<edit_carrier::drag_range> drag;
    if(state.drag_frame == ImGui::GetFrameCount())
    {
        drag = edit_carrier::drag_range{state.drag_min, state.drag_max};
    }
    edit_carrier carrier(part.type, part.get_root(), states_before.front(), shown_after, changed, drag);

    auto edits = std::make_shared<composite_action_t>();
    for(size_t i = 0; i < targets.size(); ++i)
    {
        // The drawn entity took the edit already. Only what it changed is loaded into the others.
        if(i > 0 && !changed.empty())
        {
            load_part_paths(part, targets[i], carrier.make_load(states_before[i]));
        }
        edits->add_sub_action(make_part_step(part, targets[i], states_before[i], step_path, pretty_step_path));
    }
    // Named after the row, so undo and redo point at it.
    edits->name = step_name;
    ctx.get_cached<editing_manager>().do_action(step_name, edits);
    restart_comparison(state.mixed[{part.type.info().index(), part.script_slot}]);
}

void note_drag_change(double min, double max)
{
    // Typing into a drag field, or the click that ends the typing, gives the typed value to every entity.
    if(ImGui::IsMouseDown(ImGuiMouseButton_Left) && !ImGui::GetIO().WantTextInput)
    {
        auto& state = get_state();
        state.drag_frame = ImGui::GetFrameCount();
        state.drag_min = min;
        state.drag_max = max;
    }
}

void note_drag_replaces_value()
{
    get_state().drag_frame = -1;
}

auto is_row_mixed(const std::string& row_path) -> bool
{
    auto& state = get_state();
    if(!covers_edit() || row_path.empty())
    {
        return false;
    }
    const auto path = strip_part_path(row_path, state.part.path);
    if(path.empty())
    {
        return false;
    }
    auto& rows = state.mixed[{state.part.type.info().index(), state.part.script_slot}];
    if(is_comparison_due(rows))
    {
        rows.frame = ImGui::GetFrameCount();
        compare_next_entities(state, rows);
    }
    return serialization::is_path_related(path, rows.paths);
}

void begin_assets(std::vector<asset_identity> others)
{
    get_state().other_assets = std::move(others);
}

void end_assets()
{
    get_state().other_assets.clear();
}

auto get_other_assets() -> const std::vector<asset_identity>&
{
    return get_state().other_assets;
}

asset_edit::asset_edit(entt::meta_type type,
                       std::string root,
                       std::string drawn_before,
                       std::vector<std::string> others_before)
    : type_(std::move(type))
    , root_(std::move(root))
    , drawn_before_(std::move(drawn_before))
    , others_before_(std::move(others_before))
{
}

auto asset_edit::carry(const std::string& frame_before, const std::string& drawn_after) -> std::vector<load>
{
    const auto changed = find_changed_paths(frame_before, drawn_after, root_);
    if(changed.empty())
    {
        return {};
    }
    changed_.insert(changed.begin(), changed.end());
    const auto& state = get_state();
    if(state.drag_frame == ImGui::GetFrameCount())
    {
        drag_ = std::make_pair(state.drag_min, state.drag_max);
    }
    hpp::optional<edit_carrier::drag_range> drag;
    if(drag_)
    {
        drag = edit_carrier::drag_range{drag_->first, drag_->second};
    }
    edit_carrier carrier(type_, root_, drawn_before_, drawn_after, changed_, drag);
    std::vector<load> loads;
    loads.reserve(others_before_.size());
    for(const auto& other_before : others_before_)
    {
        auto made = carrier.make_load(other_before);
        loads.push_back({std::move(made.state), std::move(made.paths)});
    }
    return loads;
}

} // namespace multi_edit
} // namespace unravel
