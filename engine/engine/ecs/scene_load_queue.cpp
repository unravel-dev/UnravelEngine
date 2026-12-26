#include "scene_load_queue.h"
#include "scene.h"

#include <engine/assets/asset_load.h>

#include <algorithm>
#include <utility>

#include <logging/logging.h>

namespace unravel
{
namespace
{
/// Waits for the load to find out.
auto can_be_loaded(asset_load& load) -> bool
{
    load.wait();
    return load.get_state() == asset_load_state::ready;
}
} // namespace

auto scene_load_queue::push_switch(std::shared_ptr<asset_load> load) -> uint32_t
{
    return push(false, std::move(load));
}

auto scene_load_queue::push_reload() -> uint32_t
{
    return push(true, nullptr);
}

auto scene_load_queue::push(bool is_reload, std::shared_ptr<asset_load> load) -> uint32_t
{
    waiting_.push_back({++last_id_, is_reload, std::move(load)});
    return last_id_;
}

void scene_load_queue::take_turn(uint32_t id, scene& target, bool call_callbacks)
{
    if(waiting_.empty() || waiting_.front().id != id)
    {
        return;
    }
    const auto turn = std::move(waiting_.front());
    waiting_.erase(waiting_.begin());
    if(is_replaced_by_switch(turn) || is_left_to_reload(turn))
    {
        return;
    }
    const bool is_loaded = turn.load != nullptr && target.commit(*turn.load, call_callbacks);
    if(turn.is_reload && !is_loaded)
    {
        target.reload(call_callbacks);
    }
}

void scene_load_queue::clear()
{
    waiting_.clear();
}

/// Whether a switch that waits loads another scene in place of @p turn, whose load is cancelled then.
auto scene_load_queue::is_replaced_by_switch(const waiting_load& turn) const -> bool
{
    if(turn.load != nullptr && turn.load->get_state() == asset_load_state::failed)
    {
        // Its turn reports why it failed.
        return false;
    }
    const auto next = find_last_switch();
    if(next == nullptr)
    {
        return false;
    }
    if(turn.load != nullptr)
    {
        if(turn.load->get_key() != next->get_key())
        {
            APPLOG_WARNING("The scene {} was not loaded, because a switch to {} was asked for right after it.",
                           turn.load->get_key(),
                           next->get_key());
        }
        turn.load->cancel();
    }
    return true;
}

/// Whether a reload that waits takes over @p turn, with the scene it would load.
auto scene_load_queue::is_left_to_reload(const waiting_load& turn) -> bool
{
    if(!turn.is_reload && !can_be_loaded(*turn.load))
    {
        return false;
    }
    const auto it = std::find_if(waiting_.begin(),
                                 waiting_.end(),
                                 [](const waiting_load& later)
                                 {
                                     return later.is_reload;
                                 });
    if(it == waiting_.end())
    {
        return false;
    }
    it->load = turn.load;
    return true;
}

/// The load of the last switch that waits and can be made, null when there is none.
auto scene_load_queue::find_last_switch() const -> std::shared_ptr<asset_load>
{
    // A copy, since waiting for a load can run code that asks for another.
    const auto waiting = waiting_;
    for(auto it = waiting.rbegin(); it != waiting.rend(); ++it)
    {
        if(!it->is_reload && can_be_loaded(*it->load))
        {
            return it->load;
        }
    }
    return nullptr;
}

} // namespace unravel
