#include "keyboard_action_map.hpp"
#include "opposing_values.hpp"

#include <algorithm>

namespace input
{
namespace
{
auto are_modifiers_down(const std::vector<key_code>& modifiers, const keyboard& device) -> bool
{
    return std::all_of(modifiers.begin(),
                       modifiers.end(),
                       [&](key_code modifier)
                       {
                           return device.is_down(modifier);
                       });
}
} // namespace

//  ----------------------------------------------------------------------------
auto keyboard_action_map::get_analog_value(const action_id_t& action, const keyboard& device) const -> float
{
    const auto& find = entries_by_action_id_.find(action);

    if(find == entries_by_action_id_.end())
    {
        return 0.0f;
    }

    opposing_values values;
    for(const auto& entry : find->second)
    {
        const bool is_held = device.is_down(entry.key) && are_modifiers_down(entry.modifiers, device);
        values.add(is_held ? entry.analog_value : 0.0f);
    }
    return values.get();
}

//  ----------------------------------------------------------------------------
auto keyboard_action_map::get_digital_value(const action_id_t& action, const keyboard& device) const -> bool
{
    const auto& find = entries_by_action_id_.find(action);

    if(find == entries_by_action_id_.end())
    {
        return false;
    }

    const auto& entries = find->second;

    for(const auto& entry : entries)
    {
        if(device.is_down(entry.key) && are_modifiers_down(entry.modifiers, device))
        {
            return true;
        }
    }

    return false;
}

//  ----------------------------------------------------------------------------
auto keyboard_action_map::is_pressed(const action_id_t& action, const keyboard& device) const -> bool
{
    const auto& find = entries_by_action_id_.find(action);

    if(find == entries_by_action_id_.end())
    {
        return false;
    }

    const auto& entries = find->second;

    for(const auto& entry : entries)
    {
        if(device.is_pressed(entry.key) && are_modifiers_down(entry.modifiers, device))
        {
            return true;
        }
    }

    return false;
}

auto keyboard_action_map::is_released(const action_id_t& action, const keyboard& device) const -> bool
{
    const auto& find = entries_by_action_id_.find(action);

    if(find == entries_by_action_id_.end())
    {
        return false;
    }

    const auto& entries = find->second;

    for(const auto& entry : entries)
    {
        if(device.is_released(entry.key) && are_modifiers_down(entry.modifiers, device))
        {
            return true;
        }
    }

    return false;
}

auto keyboard_action_map::is_down(const action_id_t& action, const keyboard& device) const -> bool
{
    const auto& find = entries_by_action_id_.find(action);

    if(find == entries_by_action_id_.end())
    {
        return false;
    }

    const auto& entries = find->second;

    for(const auto& entry : entries)
    {
        if(device.is_down(entry.key) && are_modifiers_down(entry.modifiers, device))
        {
            return true;
        }
    }

    return false;
}

//  ----------------------------------------------------------------------------
void keyboard_action_map::map(const action_id_t& action, key_code key, float analog_value)
{
    map(action, key, {}, analog_value);
}

void keyboard_action_map::map(const action_id_t& action, key_code key, const std::vector<key_code>& modifiers, float analog_value)
{
    // One binding per key and modifier set: mapping it again updates its value instead of adding a second one.
    auto& entries = entries_by_action_id_[action];
    const auto existing = std::find_if(entries.begin(),
                                       entries.end(),
                                       [&](const key_entry& entry)
                                       {
                                           return entry.key == key && entry.modifiers == modifiers;
                                       });
    if(existing != entries.end())
    {
        existing->analog_value = analog_value;
        return;
    }
    key_entry entry = {};
    entry.key = key;
    entry.modifiers = modifiers;
    entry.analog_value = analog_value;
    entries.push_back(entry);
}

} // namespace input
