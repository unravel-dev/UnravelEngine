#include "gamepad_action_map.hpp"
#include "opposing_values.hpp"

#include <algorithm>

namespace input
{
//  ----------------------------------------------------------------------------
namespace
{
auto get_axis_value(const float value,
                    const axis_range range,
                    const float min_analog_value,
                    const float max_analog_value) -> float
{
    float v{};

    switch(range)
    {
        case axis_range::full:
            v = value;
            break;
        case axis_range::positive:
            v = value > 0.0f ? value : 0.0f;
            break;
        case axis_range::negative:
            v = value < 0.0f ? value : 0.0f;
            break;
        default:
            v = value;
            break;
    }

    const float in_start = -1.0f;
    const float in_end = 1.0f;

    return (v - in_start) / (in_end - in_start) * (max_analog_value - min_analog_value) + min_analog_value;
}

/// How far an axis has to be moved for its binding to count as a held button.
constexpr float AXIS_PRESS_POINT = 0.5f;

auto is_axis_held(float value, axis_range range) -> bool
{
    const bool is_held_up = range != axis_range::negative && value >= AXIS_PRESS_POINT;
    const bool is_held_down = range != axis_range::positive && value <= -AXIS_PRESS_POINT;
    return is_held_up || is_held_down;
}

auto is_entry_down(const gamepad_action_map::gamepad_entry& entry, const gamepad& device) -> bool
{
    return entry.type == input_type::axis ? is_axis_held(device.get_axis_value(entry.value), entry.range)
                                          : device.is_down(entry.value);
}

/// Whether the entry's axis was held in the frame before this one.
auto was_axis_held(const gamepad_action_map::gamepad_entry& entry, const gamepad& device) -> bool
{
    return is_axis_held(device.get_previous_axis_value(entry.value), entry.range);
}

auto is_entry_pressed(const gamepad_action_map::gamepad_entry& entry, const gamepad& device) -> bool
{
    return entry.type == input_type::axis ? is_entry_down(entry, device) && !was_axis_held(entry, device)
                                          : device.is_pressed(entry.value);
}

auto is_entry_released(const gamepad_action_map::gamepad_entry& entry, const gamepad& device) -> bool
{
    return entry.type == input_type::axis ? !is_entry_down(entry, device) && was_axis_held(entry, device)
                                          : device.is_released(entry.value);
}

auto get_entry_analog_value(const gamepad_action_map::gamepad_entry& entry, const gamepad& device) -> float
{
    if(entry.type == input_type::axis)
    {
        return get_axis_value(device.get_axis_value(entry.value),
                              entry.range,
                              entry.min_analog_value,
                              entry.max_analog_value);
    }
    return device.is_down(entry.value) ? 1.0f : 0.0f;
}

/// Whether @p predicate holds for any binding of @p action on @p device.
template<typename Predicate>
auto any_gamepad_entry(const gamepad_action_map& map, const action_id_t& action, const gamepad& device, Predicate predicate)
    -> bool
{
    const auto found = map.entries_by_action_id_.find(action);
    return found != map.entries_by_action_id_.end() &&
           std::any_of(found->second.begin(),
                       found->second.end(),
                       [&](const gamepad_action_map::gamepad_entry& entry)
                       {
                           return predicate(entry, device);
                       });
}
} // namespace
//  ----------------------------------------------------------------------------
auto gamepad_action_map::get_analog_value(const action_id_t& action, const gamepad& device) const -> float
{
    const auto found = entries_by_action_id_.find(action);
    if(found == entries_by_action_id_.end())
    {
        return 0.0f;
    }
    opposing_values values;
    for(const auto& entry : found->second)
    {
        values.add(get_entry_analog_value(entry, device));
    }
    return values.get();
}

//  ----------------------------------------------------------------------------
auto gamepad_action_map::get_digital_value(const action_id_t& action, const gamepad& device) const -> bool
{
    return any_gamepad_entry(*this,
                             action,
                             device,
                             [](const gamepad_entry& entry, const gamepad& pad)
                             {
                                 return epsilon_not_equal(get_entry_analog_value(entry, pad), 0.0f);
                             });
}

//  ----------------------------------------------------------------------------
auto gamepad_action_map::is_pressed(const action_id_t& action, const gamepad& device) const -> bool
{
    return any_gamepad_entry(*this, action, device, is_entry_pressed);
}

auto gamepad_action_map::is_released(const action_id_t& action, const gamepad& device) const -> bool
{
    return any_gamepad_entry(*this, action, device, is_entry_released);
}

auto gamepad_action_map::is_down(const action_id_t& action, const gamepad& device) const -> bool
{
    return any_gamepad_entry(*this, action, device, is_entry_down);
}

//  ----------------------------------------------------------------------------
void gamepad_action_map::map(const action_id_t& action,
                             gamepad_axis axis,
                             axis_range range,
                             float min_analog_value,
                             float max_analog_value)
{
    // One binding per axis and range: mapping it again updates its analog values instead of adding a second one.
    auto& entries = entries_by_action_id_[action];
    const auto existing = std::find_if(entries.begin(),
                                       entries.end(),
                                       [&](const gamepad_entry& entry)
                                       {
                                           return entry.type == input_type::axis &&
                                                  entry.value == static_cast<uint32_t>(axis) && entry.range == range;
                                       });
    if(existing != entries.end())
    {
        existing->min_analog_value = min_analog_value;
        existing->max_analog_value = max_analog_value;
        return;
    }
    gamepad_entry entry = {};
    entry.type = input_type::axis;
    entry.range = range;
    entry.min_analog_value = min_analog_value;
    entry.max_analog_value = max_analog_value;
    entry.value = static_cast<uint32_t>(axis);
    entries.push_back(entry);
}

//  ----------------------------------------------------------------------------
void gamepad_action_map::map(const action_id_t& action, gamepad_button button)
{
    gamepad_entry entry = {};
    entry.type = input_type::button;
    entry.value = static_cast<uint32_t>(button);
    // Mapping a button the action has already keeps one binding.
    auto& entries = entries_by_action_id_[action];
    if(std::find(entries.begin(), entries.end(), entry) == entries.end())
    {
        entries.push_back(entry);
    }
}
} // namespace input
